"""Localization and AppKit layout tests for VM Settings Graphics UI.

Verifies:
1. Localizable.xcstrings completeness, format specifier parity, and CJK spacing
   rules across all locales for every VIMLocalized string in VIMMachineSettings.m
   and VIMD3DMetalSetupWindow.m, with no unused settings.graphics.apis.* keys.
2. User UX invariants in VIMMachineSettings.m:
   - Only actionable 3D Graphics controls (DirectX Backend and Video Memory) are
     shown; no read-only Vulkan & OpenGL status row or manual Vulkan toggles.
   - No hardcoded guest OpenGL version numbers (e.g. OpenGL 4.2/2.1/4.5) in
     host VM Settings copy.
3. Live headless AppKit rendering of VIMConfigurationWindow's Graphics pane
   across Windows 11, Windows 7, Windows Vista, Windows XP, and macOS Mojave
   in both English and Simplified Chinese when compiled app objects exist
   (via VAG_TEST_DERIVED_DATA or Source/Build/App), verifying section grouping,
   caption alignment, pre-Vista omission, and zero truncation or clipping.
"""

from __future__ import annotations

import collections
import json
import os
from pathlib import Path
import platform
import plistlib
import re
import shutil
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1]
APP_SRC = SOURCE / "VirtualIntelMac"
CATALOG = APP_SRC / "Localizable.xcstrings"

FORMAT_SPECIFIER = re.compile(
    r"%(?:(\d+)\$)?[-+ #0]*(?:\d+|\*)?(?:\.(?:\d+|\*))?(?:hh|ll|[hljztL])?([@diuoxXfFeEgGaAcCsSp%])"
)
CJK_LATIN_SPACE = re.compile(
    r"[\u3400-\u9fff][ \u00a0]+[A-Za-z0-9]|[A-Za-z0-9][ \u00a0]+[\u3400-\u9fff]"
)

REQUIRED_GRAPHICS_KEYS = (
    "settings.graphics.section-display",
    "settings.graphics.section-3d",
    "settings.graphics-adapter.title",
    "settings.graphics-adapter.label",
    "settings.graphics-adapter.neptune",
    "settings.graphics-adapter.vga",
    "settings.graphics-adapter.tooltip",
    "settings.graphics-adapter.hint-neptune",
    "settings.graphics-adapter.hint-vga",
    "settings.graphics-adapter.stop-to-change",
    "settings.graphics.windows-auto-scaling",
    "settings.graphics.windows-footer",
    "settings.graphics.windows-footer-display-only",
    "settings.directx-backend.title",
    "settings.directx-backend.tooltip",
    "settings.directx-backend.hint-dxmt",
    "settings.directx-backend.hint-ready",
    "settings.directx-backend.hint-ready-dx12",
    "settings.directx-backend.hint-missing",
    "settings.vram.title",
    "settings.driver-mode.title",
    "settings.driver-mode.signed",
    "settings.driver-mode.custom",
    "settings.driver-mode.hint-signed",
    "settings.driver-mode.test-mode-warning",
    "settings.driver-mode.pending-switch",
    "settings.driver-mode.tooltip",
    "creation.driver-mode.signed-hint",
    "creation.driver-mode.test-mode-warning",
    "settings.security.secure-boot.enable",
    "settings.security.secure-boot.unavailable-test-mode",
    "settings.security.secure-boot.requires-signed-drivers",
)

APPKIT_PROBE_OBJC = r"""
#import <Cocoa/Cocoa.h>
#import "VIMMachine.h"
#import "VIMMachineSettings.h"
#import "VIMSession.h"

@interface VIMSession (BannerToolbarProbe)
@property(nullable) NSTask *task;
@property(nullable) NSPopover *bannerPopover;
@property(nullable) NSButton *noticeToolbarButton;
- (void)installWindowControls:(BOOL)running;
- (void)showWindowsBannerWithID:(NSString *)bannerID
                       priority:(NSInteger)priority
                           icon:(NSString *)symbolName
                          title:(NSString *)title
                         detail:(NSString *)detail
                   primaryTitle:(nullable NSString *)primaryTitle
                  primaryAction:(nullable dispatch_block_t)primaryAction
                 secondaryTitle:(nullable NSString *)secondaryTitle
                secondaryAction:(nullable dispatch_block_t)secondaryAction
                  dismissAction:(nullable dispatch_block_t)dismissAction;
- (void)dismissWindowsBannerWithID:(NSString *)bannerID invokeDismissBlock:(BOOL)invokeDismissBlock;
- (IBAction)toggleActiveBannerPopover:(id)sender;
@end

@interface NSWindowController (GraphicsProbe)
@property NSString *section;
@property(nonatomic, copy) NSString *selectedCategory;
- (instancetype)initWithMachine:(VIMMachine *)machine;
- (void)render;
- (void)windowsGPUChanged:(NSPopUpButton *)sender;
@end

static void CollectViews(NSView *root, NSMutableArray<NSView *> *out) {
    if (!root) return;
    [out addObject:root];
    if ([root isKindOfClass:NSGridView.class]) {
        NSGridView *grid = (NSGridView *)root;
        for (NSInteger r = 0; r < grid.numberOfRows; r++) {
            for (NSInteger c = 0; c < grid.numberOfColumns; c++) {
                NSView *cellView = [grid cellAtColumnIndex:c rowIndex:r].contentView;
                if (cellView) CollectViews(cellView, out);
            }
        }
    }
    for (NSView *sub in root.subviews) {
        if (![out containsObject:sub]) CollectViews(sub, out);
    }
}

static NSDictionary *InspectGraphicsPane(NSString *guest, NSDictionary *extra, NSDictionary *persistedStatus, NSString *rootDir, NSString *screenshotDir, NSString *langTag) {
    NSMutableDictionary *cfg = [@{
        @"Identifier": NSUUID.UUID.UUIDString,
        @"Name": [NSString stringWithFormat:@"Test-%@", guest],
        @"Guest": guest,
        @"CPUCount": @4,
        @"MemoryMiB": @4096,
        @"Disk": @"Disks/System.qcow2",
        @"InstallState": @"installed",
    } mutableCopy];
    if (extra) [cfg addEntriesFromDictionary:extra];

    VIMMachine *machine = [VIMMachine new];
    NSString *pkg = [rootDir stringByAppendingPathComponent:[cfg[@"Name"] stringByAppendingString:@".vintelmac"]];
    if (persistedStatus) {
        NSString *stateDir = [pkg stringByAppendingPathComponent:@"State"];
        [NSFileManager.defaultManager createDirectoryAtPath:stateDir withIntermediateDirectories:YES attributes:nil error:nil];
        NSData *plist = [NSPropertyListSerialization dataWithPropertyList:persistedStatus format:NSPropertyListXMLFormat_v1_0 options:0 error:nil];
        [plist writeToFile:[stateDir stringByAppendingPathComponent:@"GuestToolsStatus.plist"] atomically:YES];
    }
    [machine setValue:[NSURL fileURLWithPath:pkg] forKey:@"URL"];
    [machine setValue:[cfg copy] forKey:@"configuration"];

    Class winCls = NSClassFromString(@"VIMConfigurationWindow");
    NSWindowController *ctrl = [[winCls alloc] initWithMachine:machine];
    ctrl.section = @"Hardware";
    ctrl.selectedCategory = @"Graphics";
    [ctrl render];
    [ctrl.window.contentView layoutSubtreeIfNeeded];

    if (screenshotDir.length) {
        NSView *content = ctrl.window.contentView;
        NSBitmapImageRep *rep = [content bitmapImageRepForCachingDisplayInRect:content.bounds];
        if (rep) {
            [content cacheDisplayInRect:content.bounds toBitmapImageRep:rep];
            NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
            NSString *fileName = [NSString stringWithFormat:@"graphics-%@-%@.png", guest, langTag ?: @"default"];
            [png writeToFile:[screenshotDir stringByAppendingPathComponent:fileName] atomically:YES];
        }
    }

    NSMutableArray<NSView *> *all = [NSMutableArray new];
    CollectViews(ctrl.window.contentView, all);

    NSView *detailDoc = nil;
    CGFloat paneHeight = 0;
    for (NSView *v in all) {
        if ([v isKindOfClass:NSScrollView.class] && [v.identifier isEqual:@"ConfigurationDetail"]) {
            detailDoc = ((NSScrollView *)v).documentView;
            paneHeight = detailDoc.subviews.firstObject.fittingSize.height;
            break;
        }
    }

    NSMutableArray<NSView *> *detailViews = [NSMutableArray new];
    CollectViews(detailDoc ?: ctrl.window.contentView, detailViews);

    NSMutableArray<NSNumber *> *gridCaptionWidths = [NSMutableArray new];
    NSMutableArray<NSArray<NSString *> *> *gridRowCaptions = [NSMutableArray new];
    NSMutableArray<NSString *> *texts = [NSMutableArray new];
    NSMutableArray<NSString *> *buttonTitles = [NSMutableArray new];
    NSMutableArray<NSString *> *popupLabels = [NSMutableArray new];
    NSMutableArray<NSString *> *layoutIssues = [NSMutableArray new];

    for (NSView *v in detailViews) {
        if ([v isKindOfClass:NSGridView.class]) {
            NSGridView *g = (NSGridView *)v;
            if (g.numberOfColumns == 2) {
                [gridCaptionWidths addObject:@([g columnAtIndex:0].width)];
                NSMutableArray<NSString *> *captions = [NSMutableArray new];
                for (NSInteger r = 0; r < g.numberOfRows; r++) {
                    NSView *cell = [g cellAtColumnIndex:0 rowIndex:r].contentView;
                    if ([cell isKindOfClass:NSTextField.class]) {
                        [captions addObject:((NSTextField *)cell).stringValue ?: @""];
                    }
                }
                [gridRowCaptions addObject:captions];
            }
        } else if ([v isKindOfClass:NSTextField.class]) {
            NSTextField *tf = (NSTextField *)v;
            if (tf.stringValue.length) [texts addObject:tf.stringValue];
            if (detailDoc && !tf.hidden && tf.stringValue.length && tf.superview) {
                NSRect rect = [tf.superview convertRect:[tf alignmentRectForFrame:tf.frame] toView:detailDoc];
                if (NSMaxX(rect) > NSWidth(detailDoc.bounds) + 1.0) {
                    [layoutIssues addObject:[NSString stringWithFormat:@"clipped-text:%@(%.1f>%.1f)", tf.stringValue, NSMaxX(rect), NSWidth(detailDoc.bounds)]];
                }
                if (tf.usesSingleLineMode || tf.maximumNumberOfLines == 1) {
                    CGFloat intrinsicW = tf.intrinsicContentSize.width;
                    if (intrinsicW != NSViewNoIntrinsicMetric && NSWidth(tf.frame) + 1.0 < intrinsicW) {
                        [layoutIssues addObject:[NSString stringWithFormat:@"truncated-text:%@(%.1f<%.1f)", tf.stringValue, NSWidth(tf.frame), intrinsicW]];
                    }
                }
            }
        } else if ([v isKindOfClass:NSPopUpButton.class]) {
            NSPopUpButton *pb = (NSPopUpButton *)v;
            if (pb.accessibilityLabel.length) [popupLabels addObject:pb.accessibilityLabel];
            if (detailDoc && !pb.hidden && pb.superview) {
                NSRect rect = [pb.superview convertRect:[pb alignmentRectForFrame:pb.frame] toView:detailDoc];
                if (NSMaxX(rect) > NSWidth(detailDoc.bounds) + 1.0) {
                    [layoutIssues addObject:[NSString stringWithFormat:@"clipped-popup:%@(%.1f>%.1f)", pb.accessibilityLabel ?: pb.titleOfSelectedItem ?: @"", NSMaxX(rect), NSWidth(detailDoc.bounds)]];
                }
            }
        } else if ([v isKindOfClass:NSButton.class]) {
            NSButton *b = (NSButton *)v;
            if (b.title.length) [buttonTitles addObject:b.title];
            if (detailDoc && !b.hidden && b.title.length && b.superview) {
                NSRect rect = [b.superview convertRect:[b alignmentRectForFrame:b.frame] toView:detailDoc];
                if (NSMaxX(rect) > NSWidth(detailDoc.bounds) + 1.0) {
                    [layoutIssues addObject:[NSString stringWithFormat:@"clipped-button:%@(%.1f>%.1f)", b.title, NSMaxX(rect), NSWidth(detailDoc.bounds)]];
                }
                CGFloat intrinsicW = b.intrinsicContentSize.width;
                if (intrinsicW != NSViewNoIntrinsicMetric && NSWidth(b.frame) + 1.0 < intrinsicW) {
                    [layoutIssues addObject:[NSString stringWithFormat:@"truncated-button:%@(%.1f<%.1f)", b.title, NSWidth(b.frame), intrinsicW]];
                }
            }
        }
    }

    CGFloat windowWidth = NSWidth(ctrl.window.contentView.bounds);
    [ctrl close];

    return @{
        @"guest": guest,
        @"name": cfg[@"Name"],
        @"windowWidth": @(windowWidth),
        @"paneHeight": @(paneHeight),
        @"gridCaptionWidths": gridCaptionWidths,
        @"gridRowCaptions": gridRowCaptions,
        @"texts": texts,
        @"buttonTitles": buttonTitles,
        @"popupLabels": popupLabels,
        @"layoutIssues": layoutIssues,
    };
}

static NSDictionary *InspectXPGPUSwitchFlow(NSString *label, NSDictionary *initialExtra, NSString *targetGPU, NSString *rootDir) {
    NSMutableDictionary *cfg = [@{
        @"FormatVersion": @1,
        @"Identifier": NSUUID.UUID.UUIDString,
        @"Name": [NSString stringWithFormat:@"Switch-%@", label],
        @"Guest": @"winxp",
        @"GuestArch": @"x86",
        @"CPUCount": @4,
        @"MemoryMiB": @3072,
        @"Disk": @"Disks/System.qcow2",
        @"InstallState": @"installed",
    } mutableCopy];
    if (initialExtra) [cfg addEntriesFromDictionary:initialExtra];

    NSString *pkg = [rootDir stringByAppendingPathComponent:[cfg[@"Name"] stringByAppendingString:@".vintelmac"]];
    NSString *stateDir = [pkg stringByAppendingPathComponent:@"State"];
    NSString *disksDir = [pkg stringByAppendingPathComponent:@"Disks"];
    [NSFileManager.defaultManager createDirectoryAtPath:stateDir withIntermediateDirectories:YES attributes:nil error:nil];
    [NSFileManager.defaultManager createDirectoryAtPath:disksDir withIntermediateDirectories:YES attributes:nil error:nil];
    [[NSData data] writeToFile:[disksDir stringByAppendingPathComponent:@"System.qcow2"] atomically:YES];
    NSString *plistPath = [pkg stringByAppendingPathComponent:@"Machine.plist"];
    NSData *initialPlist = [NSPropertyListSerialization dataWithPropertyList:cfg format:NSPropertyListXMLFormat_v1_0 options:0 error:nil];
    [initialPlist writeToFile:plistPath atomically:YES];

    NSError *loadErr = nil;
    NSURL *pkgURL = [[NSURL fileURLWithPath:pkg] URLByResolvingSymlinksInPath];
    VIMMachine *machine = [VIMMachine loadURL:pkgURL error:&loadErr];
    if (!machine) {
        return @{@"label": label, @"loadError": loadErr.localizedDescription ?: @"load failed"};
    }

    Class winCls = NSClassFromString(@"VIMConfigurationWindow");
    NSWindowController *ctrl = [[winCls alloc] initWithMachine:machine];
    ctrl.section = @"Hardware";
    ctrl.selectedCategory = @"Graphics";
    [ctrl render];
    [ctrl.window.contentView layoutSubtreeIfNeeded];

    NSDictionary *beforeDisk = [NSDictionary dictionaryWithContentsOfFile:plistPath] ?: @{};
    NSMutableArray<NSView *> *all = [NSMutableArray new];
    CollectViews(ctrl.window.contentView, all);
    NSPopUpButton *gpuPopup = nil;
    for (NSView *v in all) {
        if ([v isKindOfClass:NSPopUpButton.class] && [v.identifier isEqual:@"WindowsGPU"]) {
            gpuPopup = (NSPopUpButton *)v;
            break;
        }
    }
    BOOL foundPopup = (gpuPopup != nil);
    BOOL enabledBefore = gpuPopup ? gpuPopup.enabled : NO;
    NSString *selectedBefore = (gpuPopup && [gpuPopup.selectedItem.representedObject isKindOfClass:NSString.class]) ? gpuPopup.selectedItem.representedObject : @"";
    if (gpuPopup && targetGPU.length) {
        for (NSMenuItem *item in gpuPopup.itemArray) {
            if ([item.representedObject isEqual:targetGPU]) {
                [gpuPopup selectItem:item];
                [ctrl windowsGPUChanged:gpuPopup];
                break;
            }
        }
    }
    [ctrl.window.contentView layoutSubtreeIfNeeded];
    NSDictionary *afterDisk = [NSDictionary dictionaryWithContentsOfFile:plistPath] ?: @{};
    [ctrl close];

    return @{
        @"label": label,
        @"foundPopup": @(foundPopup),
        @"enabledBefore": @(enabledBefore),
        @"selectedBefore": selectedBefore,
        @"beforeHadWindowsGPU": @(beforeDisk[@"WindowsGPU"] != nil),
        @"afterWindowsGPU": afterDisk[@"WindowsGPU"] ?: @"",
        @"afterWindowsVRAMMiB": afterDisk[@"WindowsVRAMMiB"] ?: @0,
    };
}

static NSDictionary *InspectSecurityPane(NSString *label, NSString *guest, NSDictionary *extra, NSDictionary *persistedStatus, NSString *rootDir) {
    NSMutableDictionary *cfg = [@{
        @"Identifier": NSUUID.UUID.UUIDString,
        @"Name": [NSString stringWithFormat:@"Sec-%@", label],
        @"Guest": guest,
        @"CPUCount": @4,
        @"MemoryMiB": @4096,
        @"Disk": @"Disks/System.qcow2",
        @"InstallState": @"installed",
    } mutableCopy];
    if (extra) [cfg addEntriesFromDictionary:extra];

    NSString *pkg = [rootDir stringByAppendingPathComponent:[cfg[@"Name"] stringByAppendingString:@".vintelmac"]];
    NSString *stateDir = [pkg stringByAppendingPathComponent:@"State"];
    [NSFileManager.defaultManager createDirectoryAtPath:stateDir withIntermediateDirectories:YES attributes:nil error:nil];
    if (persistedStatus) {
        NSData *plist = [NSPropertyListSerialization dataWithPropertyList:persistedStatus format:NSPropertyListXMLFormat_v1_0 options:0 error:nil];
        [plist writeToFile:[stateDir stringByAppendingPathComponent:@"GuestToolsStatus.plist"] atomically:YES];
    }

    VIMMachine *machine = [VIMMachine new];
    [machine setValue:[NSURL fileURLWithPath:pkg] forKey:@"URL"];
    [machine setValue:[cfg copy] forKey:@"configuration"];

    Class winCls = NSClassFromString(@"VIMConfigurationWindow");
    NSWindowController *ctrl = [[winCls alloc] initWithMachine:machine];
    ctrl.section = @"Hardware";
    ctrl.selectedCategory = @"Security";
    [ctrl render];
    [ctrl.window.contentView layoutSubtreeIfNeeded];

    NSMutableArray<NSView *> *all = [NSMutableArray new];
    CollectViews(ctrl.window.contentView, all);
    BOOL hasSBCheckbox = NO;
    BOOL sbEnabled = NO;
    BOOL sbChecked = NO;
    NSMutableArray<NSString *> *texts = [NSMutableArray new];
    for (NSView *v in all) {
        if ([v isKindOfClass:NSButton.class] && [v.identifier isEqual:@"SecureBootEnabled"]) {
            NSButton *b = (NSButton *)v;
            hasSBCheckbox = YES;
            sbEnabled = b.enabled;
            sbChecked = (b.state == NSControlStateValueOn);
        } else if ([v isKindOfClass:NSTextField.class]) {
            NSTextField *tf = (NSTextField *)v;
            if (tf.stringValue.length) [texts addObject:tf.stringValue];
        }
    }
    [ctrl close];
    return @{
        @"label": label,
        @"hasSBCheckbox": @(hasSBCheckbox),
        @"sbEnabled": @(sbEnabled),
        @"sbChecked": @(sbChecked),
        @"texts": texts,
    };
}

static NSDictionary *InspectSessionToolbarBanner(NSString *label, NSSize contentSize, NSString *rootDir) {
    NSDictionary *cfg = @{
        @"Identifier": NSUUID.UUID.UUIDString,
        @"Name": [NSString stringWithFormat:@"Banner-%@", label],
        @"Guest": @"win11",
        @"GuestArch": @"x64",
        @"GuestBuild": @"26100",
        @"CPUCount": @4,
        @"MemoryMiB": @4096,
        @"Disk": @"Disks/System.qcow2",
        @"InstallState": @"installed",
    };
    VIMMachine *machine = [VIMMachine new];
    NSString *pkg = [rootDir stringByAppendingPathComponent:[cfg[@"Name"] stringByAppendingString:@".vintelmac"]];
    [machine setValue:[NSURL fileURLWithPath:pkg] forKey:@"URL"];
    [machine setValue:cfg forKey:@"configuration"];

    NSWindow *win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, contentSize.width, contentSize.height)
                                                styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
                                                  backing:NSBackingStoreBuffered
                                                    defer:NO];
    win.releasedWhenClosed = NO;
    VIMSession *session = [[VIMSession alloc] initWithWindow:win];
    [session setValue:machine forKey:@"machine"];

    NSTask *dummyTask = [NSTask new];
    dummyTask.executableURL = [NSURL fileURLWithPath:@"/bin/sleep"];
    dummyTask.arguments = @[@"10"];
    [dummyTask launchAndReturnError:nil];
    session.task = dummyTask;

    [session installWindowControls:YES];
    [win layoutIfNeeded];

    NSMutableArray<NSString *> *baseIDs = [NSMutableArray new];
    for (NSToolbarItem *ti in win.toolbar.items) [baseIDs addObject:ti.itemIdentifier];
    NSRect baseContent = win.contentView.bounds;
    NSRect baseLayout = win.contentLayoutRect;
    NSUInteger baseAccessories = win.titlebarAccessoryViewControllers.count;

    [session showWindowsBannerWithID:@"guest-tools-update"
                            priority:50
                                icon:@"arrow.down.circle"
                               title:@"Guest Tools Update Available"
                              detail:@"Guest Tools 2.3 (driver 100.6.101.58234) is ready to install."
                        primaryTitle:@"Update Guest Tools…"
                       primaryAction:nil
                      secondaryTitle:nil
                     secondaryAction:nil
                       dismissAction:nil];
    [win layoutIfNeeded];

    NSMutableArray<NSString *> *shownIDs = [NSMutableArray new];
    for (NSToolbarItem *ti in win.toolbar.items) [shownIDs addObject:ti.itemIdentifier];
    NSRect shownContent = win.contentView.bounds;
    NSRect shownLayout = win.contentLayoutRect;
    NSUInteger shownAccessories = win.titlebarAccessoryViewControllers.count;
    NSString *noticeTitle = session.noticeToolbarButton.title ?: @"";

    [session toggleActiveBannerPopover:session.noticeToolbarButton];
    [win layoutIfNeeded];
    BOOL popoverShown = session.bannerPopover.shown;
    NSRect popContent = win.contentView.bounds;
    NSRect popLayout = win.contentLayoutRect;

    [session dismissWindowsBannerWithID:@"guest-tools-update" invokeDismissBlock:NO];
    [win layoutIfNeeded];

    NSMutableArray<NSString *> *afterIDs = [NSMutableArray new];
    for (NSToolbarItem *ti in win.toolbar.items) [afterIDs addObject:ti.itemIdentifier];
    NSRect afterContent = win.contentView.bounds;
    NSRect afterLayout = win.contentLayoutRect;
    BOOL popoverAfterDismiss = session.bannerPopover.shown;

    [dummyTask terminate];
    [dummyTask waitUntilExit];
    session.task = nil;
    [win close];

    return @{
        @"label": label,
        @"baseIDs": baseIDs,
        @"shownIDs": shownIDs,
        @"afterIDs": afterIDs,
        @"baseAccessories": @(baseAccessories),
        @"shownAccessories": @(shownAccessories),
        @"noticeTitle": noticeTitle,
        @"popoverShown": @(popoverShown),
        @"popoverAfterDismiss": @(popoverAfterDismiss),
        @"contentStableOnShow": @(NSEqualRects(baseContent, shownContent)),
        @"layoutStableOnShow": @(NSEqualRects(baseLayout, shownLayout)),
        @"contentStableOnPopover": @(NSEqualRects(baseContent, popContent)),
        @"layoutStableOnPopover": @(NSEqualRects(baseLayout, popLayout)),
        @"contentStableOnDismiss": @(NSEqualRects(baseContent, afterContent)),
        @"layoutStableOnDismiss": @(NSEqualRects(baseLayout, afterLayout)),
    };
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        NSString *rootDir = argc > 1 ? @(argv[argc - 1]) : NSTemporaryDirectory();
        const char *shotEnv = getenv("VAG_GRAPHICS_UI_SCREENSHOT_DIR");
        NSString *screenshotDir = shotEnv && shotEnv[0] ? @(shotEnv) : nil;
        const char *langEnv = getenv("VAG_GRAPHICS_UI_LANG_TAG");
        NSString *langTag = langEnv && langEnv[0] ? @(langEnv) : nil;
        NSArray *graphics = @[
            InspectGraphicsPane(@"win11", @{@"GuestArch": @"x64", @"GuestBuild": @"26100", @"NeptuneBackend": @"dxmt"}, nil, rootDir, screenshotDir, langTag),
            InspectGraphicsPane(@"win11", @{@"Name": @"Test-win11-custom", @"GuestArch": @"x64", @"GuestBuild": @"26100", @"NeptuneBackend": @"dxmt", @"WindowsDriverTrack": @"custom"}, nil, rootDir, nil, langTag),
            InspectGraphicsPane(@"win11", @{@"Name": @"Test-win11-pending", @"GuestArch": @"x64", @"GuestBuild": @"26100", @"NeptuneBackend": @"dxmt", @"WindowsDriverTrack": @"signed"}, @{@"InstalledOnce": @YES, @"DriverTrack": @"custom", @"DriverVersion": @"100.6.101.58234", @"TestSigningEnabled": @YES}, rootDir, nil, langTag),
            InspectGraphicsPane(@"win10", @{@"GuestArch": @"x64", @"GuestBuild": @"19045", @"NeptuneBackend": @"dxmt"}, nil, rootDir, screenshotDir, langTag),
            InspectGraphicsPane(@"win7", @{@"GuestArch": @"x64", @"NeptuneBackend": @"dxmt"}, nil, rootDir, screenshotDir, langTag),
            InspectGraphicsPane(@"vista", @{@"GuestArch": @"x64", @"NeptuneBackend": @"dxmt"}, nil, rootDir, screenshotDir, langTag),
            InspectGraphicsPane(@"winxp", @{@"GuestArch": @"x86", @"MemoryMiB": @3072}, nil, rootDir, screenshotDir, langTag),
            InspectGraphicsPane(@"winxp", @{@"Name": @"Test-winxp-neptune", @"GuestArch": @"x86", @"MemoryMiB": @3072, @"WindowsGPU": @"neptune", @"WindowsVRAMMiB": @512, @"NeptuneBackend": @"dxmt"}, nil, rootDir, nil, langTag),
            InspectGraphicsPane(@"win2k", @{@"GuestArch": @"x86", @"MemoryMiB": @1024}, nil, rootDir, nil, langTag),
            InspectGraphicsPane(@"winxp", @{@"Name": @"Test-winxp-x64", @"GuestArch": @"x64", @"GuestVersion": @"5.2", @"GuestBuild": @"3790", @"MemoryMiB": @2048}, nil, rootDir, nil, langTag),
            InspectGraphicsPane(@"windows", @{@"Name": @"Test-win2003", @"GuestArch": @"x86", @"GuestVersion": @"5.2", @"GuestBuild": @"3790", @"MemoryMiB": @2048}, nil, rootDir, nil, langTag),
            InspectGraphicsPane(@"mojave", @{}, nil, rootDir, screenshotDir, langTag),
        ];
        NSArray *xpSwitches = @[
            InspectXPGPUSwitchFlow(@"vga-to-neptune-4g", @{@"MemoryMiB": @4096}, @"neptune", rootDir),
            InspectXPGPUSwitchFlow(@"vga-to-neptune-clamp-3g", @{@"MemoryMiB": @3072, @"WindowsGPU": @"vga", @"WindowsVRAMMiB": @1024}, @"neptune", rootDir),
            InspectXPGPUSwitchFlow(@"neptune-to-vga", @{@"MemoryMiB": @3072, @"WindowsGPU": @"neptune", @"WindowsVRAMMiB": @512}, @"vga", rootDir),
        ];
        NSArray *security = @[
            InspectSecurityPane(@"win11-fresh", @"win11", @{@"GuestArch": @"x64", @"GuestBuild": @"26100", @"FirmwareSource": @"ovmf-x64"}, nil, rootDir),
            InspectSecurityPane(@"win11-legacy-custom", @"win11", @{@"GuestArch": @"x64", @"GuestBuild": @"26100", @"FirmwareSource": @"ovmf-x64"}, @{@"InstalledOnce": @YES, @"DriverVersion": @"100.6.101.58200", @"TestSigningEnabled": @YES}, rootDir),
            InspectSecurityPane(@"win11-verified-signed", @"win11", @{@"GuestArch": @"x64", @"GuestBuild": @"26100", @"FirmwareSource": @"ovmf-x64"}, @{@"InstalledOnce": @YES, @"DriverTrack": @"signed", @"DriverVersion": @"100.6.101.58000", @"TestSigningEnabled": @NO}, rootDir),
            InspectSecurityPane(@"win10-uefi", @"win10", @{@"GuestArch": @"x64", @"GuestBuild": @"19045", @"FirmwareSource": @"ovmf-x64"}, nil, rootDir),
        ];
        NSArray *banners = @[
            InspectSessionToolbarBanner(@"standard", NSMakeSize(1280, 800), rootDir),
            InspectSessionToolbarBanner(@"narrow", NSMakeSize(520, 400), rootDir),
        ];
        NSDictionary *payload = @{@"graphics": graphics, @"xpSwitches": xpSwitches, @"security": security, @"banners": banners};
        NSData *json = [NSJSONSerialization dataWithJSONObject:payload options:0 error:nil];
        fwrite(json.bytes, 1, json.length, stdout);
        fputc('\n', stdout);
        fflush(stdout);
    }
    return 0;
}
"""


def _format_arguments(text: str) -> collections.Counter[tuple[int, str]]:
    result: collections.Counter[tuple[int, str]] = collections.Counter()
    index = 0
    for match in FORMAT_SPECIFIER.finditer(text):
        if match[2] == "%":
            continue
        index += 1
        spec = re.sub(r"^%\d+\$", "%", match[0])
        result[(int(match[1]) if match[1] else index, spec)] += 1
    return result


def _find_derived_data() -> tuple[Path, str] | None:
    env_dd = os.environ.get("VAG_TEST_DERIVED_DATA", "").strip()
    candidates = [Path(env_dd)] if env_dd else [SOURCE / "Build/App"]
    arch = platform.machine()
    settings_src_mtime = (APP_SRC / "VIMMachineSettings.m").stat().st_mtime
    session_src_mtime = (APP_SRC / "VIMSession.m").stat().st_mtime
    catalog_src_mtime = CATALOG.stat().st_mtime
    for dd in candidates:
        if not dd.is_dir():
            continue
        for config in ("Debug", "Release"):
            obj_dir = (
                dd
                / "Build/Intermediates.noindex/VirtualAeroGlass.build"
                / config
                / "Virtual Aero Glass.build/Objects-normal"
                / arch
            )
            app_dir = dd / "Build/Products" / config / "Virtual Aero Glass.app"
            settings_obj = obj_dir / "VIMMachineSettings.o"
            session_obj = obj_dir / "VIMSession.o"
            en_strings = app_dir / "Contents/Resources/en.lproj/Localizable.strings"
            if not (settings_obj.is_file() and session_obj.is_file() and en_strings.is_file()):
                continue
            if (
                settings_obj.stat().st_mtime < settings_src_mtime
                or session_obj.stat().st_mtime < session_src_mtime
                or en_strings.stat().st_mtime < catalog_src_mtime
            ):
                continue
            return dd, config
    return None


class GraphicsSettingsLocalizationTests(unittest.TestCase):
    def test_catalog_graphics_keys_complete_and_valid(self) -> None:
        doc = json.loads(CATALOG.read_text(encoding="utf-8"))
        self.assertEqual(doc["sourceLanguage"], "en")
        strings = doc["strings"]
        locales = sorted({loc for entry in strings.values() for loc in entry.get("localizations", {})})
        self.assertGreaterEqual(len(locales), 2)
        self.assertIn("en", locales)
        self.assertIn("zh-Hans", locales)

        for key in REQUIRED_GRAPHICS_KEYS:
            self.assertIn(key, strings, f"Missing required Graphics localization key: {key}")
            locs = strings[key].get("localizations", {})
            for loc in locales:
                val = locs.get(loc, {}).get("stringUnit", {}).get("value", "")
                self.assertTrue(val, f"Empty {loc} translation for {key}")
            en_val = locs["en"]["stringUnit"]["value"]
            zh_val = locs["zh-Hans"]["stringUnit"]["value"]
            self.assertEqual(_format_arguments(en_val), _format_arguments(zh_val), f"Format mismatch for {key}")
            self.assertIsNone(CJK_LATIN_SPACE.search(zh_val), f"Manual CJK/Latin space in {key}: {zh_val!r}")

        leftover_api_keys = [k for k in strings if k.startswith("settings.graphics.apis.")]
        self.assertEqual(
            leftover_api_keys,
            [],
            f"Unused non-actionable settings.graphics.apis.* keys remain in Localizable.xcstrings: {leftover_api_keys}",
        )

    def test_settings_sources_match_catalog_and_ux_policy(self) -> None:
        strings = json.loads(CATALOG.read_text(encoding="utf-8"))["strings"]
        for filename in ("VIMMachineSettings.m", "VIMD3DMetalSetupWindow.m"):
            src = (APP_SRC / filename).read_text(encoding="utf-8")
            calls = re.findall(r'VIMLocalized\(@"([^"\n]+)",\s*@"((?:[^"\\]|\\.)*)"\)', src)
            self.assertEqual(
                len(calls),
                len(re.findall(r"\bVIMLocalized\(", src)),
                f"{filename}: all VIMLocalized calls must use literal keys and fallbacks",
            )
            for key, fallback in calls:
                self.assertIn(key, strings, f"{filename}: missing catalog key {key}")
                expected_en = strings[key]["localizations"]["en"]["stringUnit"]["value"]
                self.assertEqual(json.loads('"' + fallback + '"'), expected_en, f"{filename}: fallback drift for {key}")

        settings_src = (APP_SRC / "VIMMachineSettings.m").read_text(encoding="utf-8")
        # No hardcoded guest OpenGL versions in host VM Settings UI.
        self.assertIsNone(
            re.search(r"OpenGL\s+\d+\.\d+", settings_src),
            "VIMMachineSettings.m must not hardcode guest OpenGL version numbers",
        )
        # Vulkan must remain automatic with no manual toggles or non-actionable status row.
        self.assertIsNone(
            re.search(r"checkboxWithTitle:.*Vulkan|VulkanEnabled|EnableVulkan", settings_src),
            "VIMMachineSettings.m must not expose a manual Vulkan toggle",
        )
        self.assertNotIn(
            "settings.graphics.apis.",
            settings_src,
            "VIMMachineSettings.m must not render a non-actionable Vulkan & OpenGL row",
        )
        self.assertNotIn(
            "VIMHostHasBundledVulkanICD",
            settings_src,
            "VIMMachineSettings.m must not keep dead VIMHostHasBundledVulkanICD helper",
        )

    @unittest.skipUnless(platform.system() == "Darwin", "requires macOS xcstringstool")
    def test_xcstrings_compiles_cleanly(self) -> None:
        with tempfile.TemporaryDirectory(prefix="vag-xcstrings-compile-") as td:
            subprocess.run(
                ["xcrun", "xcstringstool", "compile", str(CATALOG), "--output-directory", td],
                check=True,
                capture_output=True,
                text=True,
            )
            for lang in ("en", "zh-Hans"):
                self.assertTrue((Path(td) / f"{lang}.lproj/Localizable.strings").is_file())


@unittest.skipUnless(platform.system() == "Darwin" and platform.machine() == "arm64", "requires Apple Silicon macOS")
class GraphicsSettingsAppKitLayoutTests(unittest.TestCase):
    def test_live_graphics_pane_layout_and_localization(self) -> None:
        found = _find_derived_data()
        if found is None:
            self.skipTest("No compiled DerivedData found (set VAG_TEST_DERIVED_DATA or build Source/Build/App)")
        derived_data, config = found
        arch = platform.machine()
        obj_dir = (
            derived_data
            / "Build/Intermediates.noindex/VirtualAeroGlass.build"
            / config
            / "Virtual Aero Glass.build/Objects-normal"
            / arch
        )
        app_dir = derived_data / "Build/Products" / config / "Virtual Aero Glass.app"
        inputs = sorted(str(p) for p in obj_dir.glob("*.o") if p.name != "main.o")
        self.assertTrue(inputs, "Expected compiled app objects")

        with tempfile.TemporaryDirectory(prefix="vag-graphics-ui-probe-") as td:
            work = Path(td)
            contents = work / "GraphicsUIProbe.app/Contents"
            resources = contents / "Resources"
            executable = contents / "MacOS/GraphicsUIProbe"
            executable.parent.mkdir(parents=True)
            resources.mkdir()
            (contents / "Info.plist").write_bytes(
                plistlib.dumps(
                    {
                        "CFBundleExecutable": executable.name,
                        "CFBundleIdentifier": "com.virtualaeroglass.graphics-ui-probe",
                        "CFBundlePackageType": "APPL",
                        "CFBundleDevelopmentRegion": "en",
                    }
                )
            )
            for lproj in (app_dir / "Contents/Resources").glob("*.lproj"):
                shutil.copytree(lproj, resources / lproj.name, dirs_exist_ok=True)

            probe_src = work / "probe.m"
            probe_src.write_text(APPKIT_PROBE_OBJC, encoding="utf-8")
            subprocess.run(
                [
                    "xcrun",
                    "clang",
                    "-fobjc-arc",
                    "-fmodules",
                    "-framework",
                    "Cocoa",
                    "-lbsm",
                    "-I",
                    str(APP_SRC),
                    str(probe_src),
                    *inputs,
                    "-o",
                    str(executable),
                ],
                check=True,
                capture_output=True,
                text=True,
            )

            for lang in ("en", "zh-Hans"):
                env = os.environ.copy()
                env["VAG_GRAPHICS_UI_LANG_TAG"] = lang
                proc = subprocess.run(
                    [str(executable), "-AppleLanguages", f"({lang})", str(work)],
                    check=True,
                    capture_output=True,
                    text=True,
                    env=env,
                )
                payload = json.loads(proc.stdout)
                by_name = {item["name"]: item for item in payload["graphics"]}
                by_guest = {
                    "win11": by_name["Test-win11"],
                    "win10": by_name["Test-win10"],
                    "win7": by_name["Test-win7"],
                    "vista": by_name["Test-vista"],
                    "winxp": by_name["Test-winxp"],
                    "mojave": by_name["Test-mojave"],
                }
                sec_by_label = {item["label"]: item for item in payload["security"]}

                expected_section_display = "显示" if lang == "zh-Hans" else "Display"
                expected_section_3d = "3D图形" if lang == "zh-Hans" else "3D Graphics"
                expected_3d_captions_legacy = (
                    ["DirectX后端：", "显存："] if lang == "zh-Hans" else ["DirectX Backend:", "Video Memory:"]
                )
                expected_3d_captions_win11_x64 = (
                    ["DirectX后端：", "显存：", "驱动模式："]
                    if lang == "zh-Hans"
                    else ["DirectX Backend:", "Video Memory:", "Driver Mode:"]
                )
                expected_xp_footer = (
                    "显示更改即时生效。" if lang == "zh-Hans" else "Display changes apply immediately."
                )
                expected_xp_vga_captions = (
                    ["图形适配器："] if lang == "zh-Hans" else ["Graphics Adapter:"]
                )
                expected_xp_neptune_captions = (
                    ["图形适配器：", "DirectX后端：", "显存："]
                    if lang == "zh-Hans"
                    else ["Graphics Adapter:", "DirectX Backend:", "Video Memory:"]
                )

                # Vista, Win7, Win10, Win11 get 2 aligned grids (Display + 3D Graphics) with zero clipping/truncation;
                # ONLY 64-bit Windows 11 (>= 22000) exposes Driver Mode while Win10/Win7/Vista omit it.
                for guest in ("win11", "win10", "win7", "vista"):
                    info = by_guest[guest]
                    expected_3d_captions = (
                        expected_3d_captions_win11_x64 if guest == "win11" else expected_3d_captions_legacy
                    )
                    self.assertAlmostEqual(info["windowWidth"], 720.0, places=1)
                    self.assertEqual(len(info["gridCaptionWidths"]), 2, f"{guest}/{lang}: expected 2 grids")
                    self.assertEqual(
                        info["gridCaptionWidths"][0],
                        info["gridCaptionWidths"][1],
                        f"{guest}/{lang}: Display and 3D Graphics caption columns must align",
                    )
                    self.assertEqual(
                        info["gridRowCaptions"][1],
                        expected_3d_captions,
                        f"{guest}/{lang}: unexpected 3D Graphics rows",
                    )
                    self.assertIn(expected_section_display, info["texts"])
                    self.assertIn(expected_section_3d, info["texts"])
                    self.assertEqual(
                        info["layoutIssues"],
                        [],
                        f"{guest}/{lang}: unexpected truncation/clipping issues: {info['layoutIssues']}",
                    )
                    for text in info["texts"]:
                        self.assertNotIn("Vulkan", text, f"{guest}/{lang}: unexpected Vulkan text {text!r}")
                        self.assertNotIn("OpenGL", text, f"{guest}/{lang}: unexpected OpenGL text {text!r}")
                    for title in info["buttonTitles"]:
                        self.assertNotIn("Vulkan", title, f"{guest}/{lang}: unexpected Vulkan button {title!r}")
                    for label in info["popupLabels"]:
                        self.assertNotIn("Vulkan", label, f"{guest}/{lang}: unexpected Vulkan popup {label!r}")
                        self.assertNotIn("OpenGL", label, f"{guest}/{lang}: unexpected OpenGL popup {label!r}")

                # Windows XP SP3 x86 exposes Graphics Adapter switch even on Standard VGA (unset/vga)
                xp = by_guest["winxp"]
                self.assertEqual(len(xp["gridCaptionWidths"]), 2, f"winxp/{lang}: expected Display + 3D Graphics grids")
                self.assertEqual(
                    xp["gridCaptionWidths"][0],
                    xp["gridCaptionWidths"][1],
                    f"winxp/{lang}: Display and 3D Graphics caption columns must align",
                )
                self.assertEqual(xp["gridRowCaptions"][1], expected_xp_vga_captions)
                self.assertIn(expected_section_3d, xp["texts"])
                self.assertEqual(
                    xp["layoutIssues"],
                    [],
                    f"winxp/{lang}: unexpected truncation/clipping issues: {xp['layoutIssues']}",
                )
                for text in xp["texts"]:
                    self.assertNotIn("Vulkan", text, f"winxp/{lang}: unexpected Vulkan text {text!r}")

                # Windows XP SP3 x86 on Neptune 3D shows Adapter + DirectX Backend + Video Memory
                xp_npt = by_name["Test-winxp-neptune"]
                self.assertEqual(len(xp_npt["gridCaptionWidths"]), 2)
                self.assertEqual(xp_npt["gridCaptionWidths"][0], xp_npt["gridCaptionWidths"][1])
                self.assertEqual(xp_npt["gridRowCaptions"][1], expected_xp_neptune_captions)
                self.assertEqual(
                    xp_npt["layoutIssues"],
                    [],
                    f"winxp-neptune/{lang}: unexpected truncation/clipping issues: {xp_npt['layoutIssues']}",
                )

                # Windows 2000, XP x64, and Server 2003 NEVER expose Neptune 3D / Graphics Adapter
                for legacy_name in ("Test-win2k", "Test-winxp-x64", "Test-win2003"):
                    legacy = by_name[legacy_name]
                    self.assertEqual(len(legacy["gridCaptionWidths"]), 1, f"{legacy_name}/{lang}: must omit 3D Graphics")
                    self.assertNotIn(expected_section_3d, legacy["texts"])
                    self.assertIn(expected_xp_footer, legacy["texts"])
                    self.assertEqual(legacy["layoutIssues"], [])
                    for text in legacy["texts"]:
                        self.assertNotIn("Vulkan", text)
                        self.assertNotIn("OpenGL", text)

                # Verify XP SP3 x86 VGA <-> Neptune switching persistence & 32-bit PCI VRAM clamping
                sw_by_label = {item["label"]: item for item in payload["xpSwitches"]}
                sw_4g = sw_by_label["vga-to-neptune-4g"]
                self.assertTrue(sw_4g["foundPopup"])
                self.assertTrue(sw_4g["enabledBefore"])
                self.assertEqual(sw_4g["selectedBefore"], "vga")
                self.assertFalse(sw_4g["beforeHadWindowsGPU"])
                self.assertEqual(sw_4g["afterWindowsGPU"], "neptune")
                self.assertEqual(sw_4g["afterWindowsVRAMMiB"], 256)

                sw_clamp = sw_by_label["vga-to-neptune-clamp-3g"]
                self.assertEqual(sw_clamp["selectedBefore"], "vga")
                self.assertEqual(sw_clamp["afterWindowsGPU"], "neptune")
                self.assertEqual(sw_clamp["afterWindowsVRAMMiB"], 512)

                sw_back = sw_by_label["neptune-to-vga"]
                self.assertEqual(sw_back["selectedBefore"], "neptune")
                self.assertEqual(sw_back["afterWindowsGPU"], "vga")
                self.assertEqual(sw_back["afterWindowsVRAMMiB"], 512)

                # macOS Mojave stays untouched (1 grid, no Windows 3D section)
                mojave = by_guest["mojave"]
                self.assertEqual(len(mojave["gridCaptionWidths"]), 1)
                self.assertNotIn(expected_section_3d, mojave["texts"])
                self.assertEqual(
                    mojave["layoutIssues"],
                    [],
                    f"mojave/{lang}: unexpected truncation/clipping issues: {mojave['layoutIssues']}",
                )

                # Win11 Driver Mode inline captions across signed, custom, and stopped pending-switch states
                expected_signed_hint = (
                    "无桌面水印，支持UEFI安全启动与硬件3D加速。"
                    if lang == "zh-Hans"
                    else "No watermark. Supports UEFI Secure Boot and hardware 3D."
                )
                expected_custom_hint = (
                    "重度DirectX 11游戏性能更高；显示测试模式水印且关闭安全启动。"
                    if lang == "zh-Hans"
                    else "Faster heavy DirectX 11 games. Shows a Test Mode watermark; Secure Boot is off."
                )
                expected_pending_hint = (
                    "请启动Windows并运行客户机工具中的Setup.exe以完成切换。"
                    if lang == "zh-Hans"
                    else "Start Windows and run Setup.exe from Guest Tools to finish switching."
                )
                self.assertIn(expected_signed_hint, by_name["Test-win11"]["texts"])
                self.assertIn(expected_custom_hint, by_name["Test-win11-custom"]["texts"])
                self.assertEqual(by_name["Test-win11-custom"]["layoutIssues"], [])
                self.assertIn(expected_pending_hint, by_name["Test-win11-pending"]["texts"])
                self.assertEqual(by_name["Test-win11-pending"]["layoutIssues"], [])

                # Security pane Secure Boot checkbox gating & actionable hints
                self.assertTrue(sec_by_label["win11-fresh"]["hasSBCheckbox"])
                self.assertTrue(sec_by_label["win11-fresh"]["sbEnabled"])
                self.assertTrue(sec_by_label["win11-legacy-custom"]["hasSBCheckbox"])
                self.assertFalse(sec_by_label["win11-legacy-custom"]["sbEnabled"])
                expected_sb_requires = (
                    "请先启动Windows并通过客户机工具安装标准（微软签名）驱动，再启用安全启动。"
                    if lang == "zh-Hans"
                    else "Start Windows and install Standard (Microsoft-Signed) drivers from Guest Tools before enabling Secure Boot."
                )
                self.assertIn(expected_sb_requires, sec_by_label["win11-legacy-custom"]["texts"])
                self.assertTrue(sec_by_label["win11-verified-signed"]["hasSBCheckbox"])
                self.assertTrue(sec_by_label["win11-verified-signed"]["sbEnabled"])
                self.assertFalse(sec_by_label["win10-uefi"]["hasSBCheckbox"])

                # Session toolbar notification banner (zero contentView/contentLayoutRect resize!)
                expected_notice_title = "更新客户机工具" if lang == "zh-Hans" else "Update Guest Tools"
                for b in payload["banners"]:
                    self.assertNotIn("GuestNotice", b["baseIDs"])
                    self.assertIn("GuestPause", b["baseIDs"])
                    self.assertIn("GuestNotice", b["shownIDs"])
                    self.assertLess(b["shownIDs"].index("GuestNotice"), b["shownIDs"].index("GuestPause"))
                    self.assertNotIn("GuestNotice", b["afterIDs"])
                    self.assertEqual(b["baseAccessories"], 0)
                    self.assertEqual(b["shownAccessories"], 0)
                    self.assertEqual(b["noticeTitle"], expected_notice_title)
                    self.assertTrue(b["contentStableOnShow"], f"{b['label']}/{lang}: contentView resized on banner show")
                    self.assertTrue(b["layoutStableOnShow"], f"{b['label']}/{lang}: contentLayoutRect resized on banner show")
                    self.assertTrue(b["contentStableOnPopover"], f"{b['label']}/{lang}: contentView resized on popover")
                    self.assertTrue(b["layoutStableOnPopover"], f"{b['label']}/{lang}: contentLayoutRect resized on popover")
                    self.assertTrue(b["contentStableOnDismiss"], f"{b['label']}/{lang}: contentView resized on dismiss")
                    self.assertTrue(b["layoutStableOnDismiss"], f"{b['label']}/{lang}: contentLayoutRect resized on dismiss")
                    self.assertFalse(b["popoverAfterDismiss"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
