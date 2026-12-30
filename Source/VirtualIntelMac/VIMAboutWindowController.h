#import <Cocoa/Cocoa.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, VIMAboutTabIndex) {
    VIMAboutTabOverview = 0,
    VIMAboutTabContributors = 1,
    VIMAboutTabLicenses = 2,
};

@interface VIMAboutWindowController : NSWindowController

+ (instancetype)sharedController;
+ (void)showAbout;

@property (nonatomic, readonly) NSPanel *aboutPanel;
@property (nonatomic, readonly) NSInteger selectedTabIndex;
@property (nonatomic, readonly, copy) NSArray<NSDictionary<NSString *, NSString *> *> *licenseDocuments;
@property (nonatomic, readonly) NSInteger selectedLicenseIndex;

- (void)selectTabIndex:(NSInteger)index;
- (void)selectLicenseAtIndex:(NSInteger)index;
- (NSString *)currentLicenseText;
- (void)reloadLicensesFromDirectory:(nullable NSURL *)directoryURL;

@end

NS_ASSUME_NONNULL_END
