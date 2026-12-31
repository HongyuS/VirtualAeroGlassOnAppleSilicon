"""Localization, contributor completeness, and live AppKit UI tests for the About panel."""

from __future__ import annotations

import collections
import json
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = Path(__file__).resolve().parents[2]
SOURCE = REPO_ROOT / "Source"
APP_SRC = SOURCE / "VirtualIntelMac"
CATALOG = APP_SRC / "Localizable.xcstrings"

FORMAT_SPECIFIER = re.compile(
    r"%(?:(\d+)\$)?[-+ #0]*(?:\d+|\*)?(?:\.(?:\d+|\*))?(?:hh|ll|[hljztL])?([@diuoxXfFeEgGaAcCsSp%])"
)
CJK_LATIN_SPACE = re.compile(
    r"[\u3400-\u9fff][ \u00a0]+[A-Za-z0-9]|[A-Za-z0-9][ \u00a0]+[\u3400-\u9fff]"
)

REQUIRED_CONTRIBUTOR_TOKENS = (
    ("Hongyu Shi", "HongyuS"),
    ("AotianNeo", "AotianNeo"),
    ("Spencer Maqa", "maqa588"),
    ("nfzerox", "nfzerox"),
    ("Sam Henri Gold", "samhenrigold"),
    ("Daniel", "yang05051"),
    ("Dan Chapman", "dantchapman"),
    ("Ry", "Ry6000"),
    ("timi2506", "timi2506"),
    ("netsflex", "netsflex"),
    ("Damon Lu", "WhatDamon"),
    ("nyg", "nyg"),
    ("UrkiMimi", "UrkiMimi"),
    ("Brad Laue", "brad-x"),
    ("Ely Wright", "KiwiOnGit"),
    ("Nihaal Sharma", "neon443"),
    ("Zach Bennoui", "ZachB100"),
    ("いえなが", "ienaga045"),
)

PROBE_OBJC = r"""
#import <Cocoa/Cocoa.h>
#import "VIMAboutWindowController.h"

static void CollectVisibleViews(NSView *root, NSMutableArray<NSView *> *out) {
    if (!root || root.hidden) return;
    [out addObject:root];
    // Do not descend into AppKit's private TextKit 2 rendering surface subviews inside NSTextView.
    if ([root isKindOfClass:NSTextView.class]) return;
    for (NSView *sub in root.subviews) {
        CollectVisibleViews(sub, out);
    }
}

static NSArray<NSString *> *AuditVisibleLayout(NSView *root, NSView *boundsRef) {
    NSMutableArray<NSView *> *views = [NSMutableArray array];
    CollectVisibleViews(root, views);
    NSMutableArray<NSString *> *issues = [NSMutableArray array];

    for (NSView *v in views) {
        if (!v.superview) continue;
        NSView *container = boundsRef ?: root;
        // Skip checks for views inside NSScrollView documentViews against the outer window height,
        // and instead check horizontal clipping against their scroll view's documentView width.
        NSScrollView *enclosingScroll = v.enclosingScrollView;
        if (enclosingScroll && v != enclosingScroll && ![v isKindOfClass:NSScroller.class] && [v isDescendantOf:enclosingScroll.documentView]) {
            NSView *doc = enclosingScroll.documentView;
            if (doc && v != doc) {
                NSRect rectInDoc = [v.superview convertRect:[v alignmentRectForFrame:v.frame] toView:doc];
                if (NSMaxX(rectInDoc) > NSWidth(doc.bounds) + 1.5) {
                    [issues addObject:[NSString stringWithFormat:@"scroll-clipped-x:%@(%.1f>%.1f)",
                                       NSStringFromClass(v.class), NSMaxX(rectInDoc), NSWidth(doc.bounds)]];
                }
            } else if (v == doc && [v isKindOfClass:NSTextView.class]) {
                NSTextView *tv = (NSTextView *)v;
                if (NSWidth(tv.frame) > NSWidth(enclosingScroll.contentView.bounds) + 1.5) {
                    [issues addObject:[NSString stringWithFormat:@"textview-overflow-x:(%.1f>%.1f)",
                                       NSWidth(tv.frame), NSWidth(enclosingScroll.contentView.bounds)]];
                }
                if (tv.textContainer.containerSize.width > NSWidth(tv.bounds) + 0.5) {
                    [issues addObject:[NSString stringWithFormat:@"textcontainer-overflow-x:(%.1f>%.1f)",
                                       tv.textContainer.containerSize.width, NSWidth(tv.bounds)]];
                }
            }
        } else if (v != container && ![v isKindOfClass:NSScroller.class]) {
            NSRect rect = [v.superview convertRect:[v alignmentRectForFrame:v.frame] toView:container];
            if (NSMaxX(rect) > NSWidth(container.bounds) + 1.5 || NSMaxY(rect) > NSHeight(container.bounds) + 1.5) {
                [issues addObject:[NSString stringWithFormat:@"clipped:%@(%.1f,%.1f vs %.1f,%.1f)",
                                   NSStringFromClass(v.class), NSMaxX(rect), NSMaxY(rect),
                                   NSWidth(container.bounds), NSHeight(container.bounds)]];
            }
        }

        if ([v isKindOfClass:NSButton.class]) {
            NSButton *b = (NSButton *)v;
            if (b.bordered && b.title.length) {
                CGFloat intrinsicW = b.intrinsicContentSize.width;
                if (intrinsicW != NSViewNoIntrinsicMetric && NSWidth(b.frame) + 1.0 < intrinsicW) {
                    [issues addObject:[NSString stringWithFormat:@"truncated-button:%@(%.1f<%.1f)",
                                       b.title, NSWidth(b.frame), intrinsicW]];
                }
            }
        }

        if ([v isKindOfClass:NSStackView.class]) {
            NSArray<NSView *> *arranged = ((NSStackView *)v).arrangedSubviews;
            for (NSUInteger i = 0; i < arranged.count; i++) {
                NSView *a = arranged[i];
                if (a.hidden) continue;
                NSRect ra = [a alignmentRectForFrame:a.frame];
                for (NSUInteger j = i + 1; j < arranged.count; j++) {
                    NSView *b = arranged[j];
                    if (b.hidden) continue;
                    NSRect rb = [b alignmentRectForFrame:b.frame];
                    NSRect inter = NSIntersectionRect(ra, rb);
                    if (NSWidth(inter) > 1.5 && NSHeight(inter) > 1.5) {
                        [issues addObject:[NSString stringWithFormat:@"stack-overlap:%@ vs %@ (%.1fx%.1f)",
                                           NSStringFromClass(a.class), NSStringFromClass(b.class),
                                           NSWidth(inter), NSHeight(inter)]];
                    }
                }
            }
        }
    }
    return issues;
}

static NSArray<NSString *> *CollectTexts(NSView *root) {
    NSMutableArray<NSView *> *views = [NSMutableArray array];
    CollectVisibleViews(root, views);
    NSMutableArray<NSString *> *texts = [NSMutableArray array];
    for (NSView *v in views) {
        if ([v isKindOfClass:NSTextField.class]) {
            NSString *s = ((NSTextField *)v).stringValue;
            if (s.length) [texts addObject:s];
        } else if ([v isKindOfClass:NSTextView.class]) {
            NSString *s = ((NSTextView *)v).string;
            if (s.length) [texts addObject:s];
        } else if ([v isKindOfClass:NSButton.class]) {
            NSButton *b = (NSButton *)v;
            NSString *t = b.attributedTitle.string.length ? b.attributedTitle.string : b.title;
            if (t.length) [texts addObject:t];
            if (b.toolTip.length) [texts addObject:b.toolTip];
        }
    }
    return texts;
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];

        [VIMAboutWindowController showAbout];
        VIMAboutWindowController *ctrl = [VIMAboutWindowController sharedController];
        NSPanel *firstPanel = ctrl.aboutPanel;
        [VIMAboutWindowController showAbout];
        NSPanel *secondPanel = ctrl.aboutPanel;

        BOOL isPanel = [firstPanel isKindOfClass:NSPanel.class];
        BOOL singletonReused = (firstPanel == secondPanel && firstPanel != nil);

        NSMutableDictionary *result = [NSMutableDictionary dictionary];
        result[@"isPanel"] = @(isPanel);
        result[@"singletonReused"] = @(singletonReused);
        result[@"panelTitle"] = firstPanel.title ?: @"";

        // Tab 0: Overview
        [ctrl selectTabIndex:VIMAboutTabOverview];
        [firstPanel.contentView layoutSubtreeIfNeeded];
        result[@"overviewTexts"] = CollectTexts(firstPanel.contentView);
        result[@"overviewIssues"] = AuditVisibleLayout(firstPanel.contentView, firstPanel.contentView);

        // Tab 1: Contributors
        [ctrl selectTabIndex:VIMAboutTabContributors];
        [firstPanel.contentView layoutSubtreeIfNeeded];
        result[@"contributorsTexts"] = CollectTexts(firstPanel.contentView);
        result[@"contributorsIssues"] = AuditVisibleLayout(firstPanel.contentView, firstPanel.contentView);

        // Tab 2: Licenses
        [ctrl selectTabIndex:VIMAboutTabLicenses];
        [firstPanel.contentView layoutSubtreeIfNeeded];
        result[@"licensesIssues"] = AuditVisibleLayout(firstPanel.contentView, firstPanel.contentView);
        result[@"licenseCount"] = @(ctrl.licenseDocuments.count);
        result[@"defaultLicenseFilename"] = ctrl.licenseDocuments.count ? (ctrl.licenseDocuments[0][@"filename"] ?: @"") : @"";
        result[@"defaultLicenseText"] = [ctrl currentLicenseText];

        NSMutableDictionary<NSString *, NSNumber *> *licenseLengths = [NSMutableDictionary dictionary];
        NSMutableArray<NSString *> *licenseFilenames = [NSMutableArray array];
        for (NSInteger i = 0; i < (NSInteger)ctrl.licenseDocuments.count; i++) {
            NSString *fname = ctrl.licenseDocuments[(NSUInteger)i][@"filename"] ?: @"";
            [licenseFilenames addObject:fname];
            [ctrl selectLicenseAtIndex:i];
            licenseLengths[fname] = @([ctrl currentLicenseText].length);
        }
        result[@"licenseFilenames"] = licenseFilenames;
        result[@"licenseLengths"] = licenseLengths;

        // Verify bold-wrapped and code-wrapped markdown links retain NSLinkAttributeName.
        NSMutableDictionary<NSString *, NSNumber *> *markdownLinkChecks = [NSMutableDictionary dictionary];
        for (NSInteger i = 0; i < (NSInteger)ctrl.licenseDocuments.count; i++) {
            NSString *fname = ctrl.licenseDocuments[(NSUInteger)i][@"filename"] ?: @"";
            if ([fname isEqualToString:@"NestedMarkdownTest.md"]) {
                [ctrl selectLicenseAtIndex:i];
                NSTextView *tv = [ctrl valueForKey:@"licenseTextView"];
                NSAttributedString *attr = tv.textStorage;
                NSRange boldRange = [attr.string rangeOfString:@"Bold Link"];
                NSRange codeRange = [attr.string rangeOfString:@"Code Link"];
                NSURL *boldURL = (boldRange.location != NSNotFound) ? [attr attribute:NSLinkAttributeName atIndex:boldRange.location effectiveRange:NULL] : nil;
                NSURL *codeURL = (codeRange.location != NSNotFound) ? [attr attribute:NSLinkAttributeName atIndex:codeRange.location effectiveRange:NULL] : nil;
                markdownLinkChecks[@"boldLinkPreserved"] = @([boldURL.absoluteString isEqualToString:@"https://example.com"]);
                markdownLinkChecks[@"codeLinkPreserved"] = @([codeURL.absoluteString isEqualToString:@"https://example.org"]);
                break;
            }
        }
        result[@"markdownLinkChecks"] = markdownLinkChecks;

        // Verify Esc (cancelOperation:) closes cleanly
        [firstPanel orderFront:nil];
        BOOL visibleBeforeEsc = firstPanel.visible;
        [firstPanel cancelOperation:nil];
        BOOL visibleAfterEsc = firstPanel.visible;
        result[@"visibleBeforeEsc"] = @(visibleBeforeEsc);
        result[@"visibleAfterEsc"] = @(visibleAfterEsc);

        NSData *json = [NSJSONSerialization dataWithJSONObject:result options:0 error:nil];
        fwrite(json.bytes, 1, json.length, stdout);
        return 0;
    }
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


class AboutWindowUITests(unittest.TestCase):
    def test_about_localization_catalog_and_source_parity(self):
        catalog = json.loads(CATALOG.read_text(encoding="utf-8"))
        strings = catalog["strings"]
        self.assertNotIn("appdelegate.about-credits-winfsp", strings)

        about_src = (APP_SRC / "VIMAboutWindowController.m").read_text(encoding="utf-8")
        calls = re.findall(r'VIMLocalized\(@"([^"\n]+)",\s*@"((?:[^"\\]|\\.)*)"\)', about_src)
        self.assertGreaterEqual(len(calls), 30)
        for key, fallback in calls:
            self.assertIn(key, strings, f"Missing localization key: {key}")
            en = strings[key]["localizations"]["en"]["stringUnit"]["value"]
            zh = strings[key]["localizations"]["zh-Hans"]["stringUnit"]["value"]
            self.assertEqual(json.loads(f'"{fallback}"'), en, f"Fallback mismatch for {key}")
            self.assertTrue(en and zh, f"Empty localization for {key}")
            self.assertIsNone(CJK_LATIN_SPACE.search(zh), f"Manual CJK/Latin space in {key}: {zh!r}")
            self.assertEqual(_format_arguments(en), _format_arguments(zh), f"Format specifier mismatch for {key}")

    def test_appdelegate_and_readme_contributors_complete(self):
        app_delegate = (APP_SRC / "AppDelegate.m").read_text(encoding="utf-8")
        self.assertIn("[VIMAboutWindowController showAbout]", app_delegate)
        self.assertNotIn("orderFrontStandardAboutPanelWithOptions:", app_delegate)

        readme = (REPO_ROOT / "README.md").read_text(encoding="utf-8")
        about_src = (APP_SRC / "VIMAboutWindowController.m").read_text(encoding="utf-8")
        for name, handle in REQUIRED_CONTRIBUTOR_TOKENS:
            self.assertIn(name, about_src, f"Missing contributor name in About UI: {name}")
            self.assertIn(f"https://github.com/{handle}", about_src, f"Missing verified GitHub URL in About UI: {handle}")
            self.assertIn(handle, readme, f"Missing contributor handle in README.md Credits: {handle}")

    @unittest.skipUnless(sys.platform == "darwin", "AppKit About panel UI test requires macOS")
    def test_live_appkit_about_panel_en_and_zh(self):
        with tempfile.TemporaryDirectory(prefix="vag-about-ui-test-") as td:
            work = Path(td)
            app = work / "AboutUITest.app"
            contents = app / "Contents"
            macos_dir = contents / "MacOS"
            resources = contents / "Resources"
            licenses = resources / "Licenses"
            macos_dir.mkdir(parents=True)
            licenses.mkdir(parents=True)

            (contents / "Info.plist").write_bytes(
                plistlib.dumps({
                    "CFBundleExecutable": "AboutUITest",
                    "CFBundleIdentifier": "com.hongyus.virtualaeroglass.about-ui-test",
                    "CFBundleName": "Virtual Aero Glass",
                    "CFBundlePackageType": "APPL",
                    "CFBundleShortVersionString": "3.0.0",
                    "CFBundleVersion": "42",
                    "CFBundleDevelopmentRegion": "en",
                })
            )

            subprocess.run(
                ["xcrun", "xcstringstool", "compile", str(CATALOG), "--output-directory", str(resources)],
                check=True,
                capture_output=True,
            )

            # Stage real repo licenses + a synthetic extra file to verify dynamic discovery.
            shutil.copyfile(REPO_ROOT / "THIRD_PARTY_NOTICES.md", licenses / "THIRD_PARTY_NOTICES.md")
            shutil.copyfile(REPO_ROOT / "LICENSE", licenses / "VirtualAeroGlass-LICENSE.txt")
            shutil.copyfile(SOURCE / "vendor/qemu/COPYING", licenses / "QEMU-GPL-2.0.txt")
            shutil.copyfile(SOURCE / "vendor/licenses/viogpu-wddm-LICENSE.txt", licenses / "viogpu-wddm-LICENSE.txt")
            shutil.copyfile(SOURCE / "vendor/licenses/virtio-win-LICENSE.txt", licenses / "virtio-win-LICENSE.txt")
            shutil.copyfile(SOURCE / "vendor/licenses/Mesa-LICENSE.txt", licenses / "Mesa-LICENSE.txt")
            shutil.copyfile(SOURCE / "vendor/usbredir/COPYING.LIB", licenses / "usbredir-LGPL-2.1.txt")
            (licenses / "ExtraComponent-BSD.txt").write_text("Extra component BSD license text.\n", encoding="utf-8")
            (licenses / "NestedMarkdownTest.md").write_text(
                "# Nested Link Test\n\nSee **[Bold Link](https://example.com)** and [`Code Link`](https://example.org).\n",
                encoding="utf-8",
            )

            probe_src = work / "probe.m"
            probe_src.write_text(PROBE_OBJC, encoding="utf-8")
            binary = macos_dir / "AboutUITest"
            subprocess.run(
                [
                    "xcrun",
                    "clang",
                    "-fobjc-arc",
                    "-fmodules",
                    "-framework",
                    "Cocoa",
                    "-I",
                    str(APP_SRC),
                    str(APP_SRC / "VIMAboutWindowController.m"),
                    str(probe_src),
                    "-o",
                    str(binary),
                ],
                check=True,
                capture_output=True,
            )

            for lang, expected_version in (
                ("en", "Version 3.0.0 (Build 42)"),
                ("zh-Hans", "版本3.0.0（构建42）"),
            ):
                with self.subTest(language=lang):
                    proc = subprocess.run(
                        [str(binary), "-AppleLanguages", f"({lang})"],
                        check=True,
                        capture_output=True,
                        text=True,
                    )
                    report = json.loads(proc.stdout)
                    self.assertTrue(report["isPanel"], "About window must be an NSPanel for menu/diagnostic compatibility")
                    self.assertTrue(report["singletonReused"], "Repeated showAbout must reuse the single panel")
                    self.assertEqual(report["overviewIssues"], [], f"Overview layout issues ({lang}): {report['overviewIssues']}")
                    self.assertEqual(report["contributorsIssues"], [], f"Contributors layout issues ({lang}): {report['contributorsIssues']}")
                    self.assertEqual(report["licensesIssues"], [], f"Licenses layout issues ({lang}): {report['licensesIssues']}")

                    overview_blob = "\n".join(report["overviewTexts"])
                    self.assertIn(expected_version, overview_blob)
                    self.assertIn("HongyuS", overview_blob)
                    self.assertIn("WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos", overview_blob)
                    self.assertIn("Turing Software, LLC", overview_blob)
                    self.assertIn("Red Hat, Inc.", overview_blob)

                    contributors_blob = "\n".join(report["contributorsTexts"])
                    for name, handle in REQUIRED_CONTRIBUTOR_TOKENS:
                        self.assertIn(name, contributors_blob, f"Missing {name} in Contributors ({lang})")
                        self.assertIn(handle, contributors_blob, f"Missing {handle} in Contributors ({lang})")
                    self.assertIn("Turing Software, LLC (UTM)", contributors_blob)
                    self.assertIn("Red Hat, Inc. / Fedora virtio-win", contributors_blob)

                    self.assertEqual(report["defaultLicenseFilename"], "THIRD_PARTY_NOTICES.md")
                    self.assertIn("Turing Software, LLC", report["defaultLicenseText"])
                    self.assertIn("Red Hat, Inc.", report["defaultLicenseText"])
                    self.assertIn("WinFsp", report["defaultLicenseText"])

                    expected_order_prefix = [
                        "THIRD_PARTY_NOTICES.md",
                        "VirtualAeroGlass-LICENSE.txt",
                        "QEMU-GPL-2.0.txt",
                        "viogpu-wddm-LICENSE.txt",
                        "virtio-win-LICENSE.txt",
                        "Mesa-LICENSE.txt",
                        "usbredir-LGPL-2.1.txt",
                        "ExtraComponent-BSD.txt",
                        "NestedMarkdownTest.md",
                    ]
                    self.assertEqual(report["licenseFilenames"], expected_order_prefix)
                    for fname in expected_order_prefix:
                        self.assertGreater(report["licenseLengths"][fname], 20, f"License text empty for {fname}")
                    self.assertEqual(
                        report["markdownLinkChecks"],
                        {"boldLinkPreserved": True, "codeLinkPreserved": True},
                        f"Nested markdown link attributes lost ({lang}): {report['markdownLinkChecks']}",
                    )

                    self.assertFalse(report["visibleAfterEsc"], "Esc (cancelOperation:) must close the About panel")


if __name__ == "__main__":
    unittest.main()
