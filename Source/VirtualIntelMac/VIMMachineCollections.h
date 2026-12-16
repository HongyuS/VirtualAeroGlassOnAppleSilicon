#pragma once
#import "VIMMachine.h"
#import "VIMImageSlots.h"
#import "VIMLocalization.h"

NS_ASSUME_NONNULL_BEGIN

// These builders run synchronously under Configuration.lock. Capture the
// selection shown to the user, never a list to write back from the UI.
typedef NSDictionary * _Nullable (^VIMCollectionEdit)(NSDictionary *current, NSError **error);
@interface VIMMachine (CollectionUpdates)
- (BOOL)saveCollectionEdit:(VIMCollectionEdit)edit error:(NSError **)error;
@end

static inline NSDictionary * _Nullable VIMCollectionConflict(NSString *key, NSError **error) {
    if (error) *error = [NSError errorWithDomain:@"VirtualIntelMac.Machine" code:1 userInfo:@{
        @"Setting":key, NSLocalizedDescriptionKey:[NSString stringWithFormat:
            VIMLocalized(@"vimmachine.collection-changed", @"The selected item in %@ has changed or is ambiguous. Refresh the list and try again."), key]}];
    return nil;
}

// Compare shared folder names case-insensitively on ASCII A-Z.
static inline NSData *VIMShareNameKey(NSString *name) {
    NSMutableData *data = [[name dataUsingEncoding:NSUTF8StringEncoding allowLossyConversion:YES] mutableCopy];
    unsigned char *bytes = data.mutableBytes;
    for (NSUInteger i = 0; i < data.length; i++)
        if (bytes[i] >= 'A' && bytes[i] <= 'Z') bytes[i] += 'a' - 'A';
    return data;
}

// A missing expected entry means add, a missing patch means remove. The
// entry must still match even when another writer has moved it to a new row.
static inline VIMCollectionEdit VIMNamedItemEdit(NSString *key, NSArray *defaults,
                                                NSDictionary * _Nullable expected,
                                                NSDictionary * _Nullable patch) {
    return ^NSDictionary *(NSDictionary *current, NSError **error) {
        NSArray *entries = current[key] ?: defaults;
        if ((expected && ![expected isKindOfClass:NSDictionary.class]) ||
            (patch && ![patch isKindOfClass:NSDictionary.class])) return VIMCollectionConflict(key, error);
        NSString *name = (expected ?: patch)[@"Name"];
        if (![entries isKindOfClass:NSArray.class] || ![name isKindOfClass:NSString.class])
            return VIMCollectionConflict(key, error);
        id target = VIMShareNameKey(name);
        NSUInteger match = NSNotFound;
        for (NSUInteger index = 0; index < entries.count; index++) {
            NSDictionary *entry = entries[index];
            if (![entry isKindOfClass:NSDictionary.class] || ![entry[@"Name"] isKindOfClass:NSString.class])
                return VIMCollectionConflict(key, error);
            if (![VIMShareNameKey(entry[@"Name"]) isEqual:target]) continue;
            if (match != NSNotFound || ![entry isEqual:expected]) return VIMCollectionConflict(key, error);
            match = index;
        }
        NSMutableArray *updated = [entries mutableCopy];
        if (!expected) [updated addObject:patch];
        else if (match == NSNotFound) return VIMCollectionConflict(key, error);
        else if (!patch) [updated removeObjectAtIndex:match];
        else {
            NSMutableDictionary *entry = [entries[match] mutableCopy];
            [entry addEntriesFromDictionary:patch];
            updated[match] = entry;
        }
        return @{key:updated};
    };
}

static inline VIMCollectionEdit VIMAddSharedFolder(NSURL *directory) {
    // Check accessibility before locking. Configured folders may be offline.
    BOOL isDirectory = NO;
    NSFileManager *fm = NSFileManager.defaultManager;
    if (!directory.isFileURL || ![fm fileExistsAtPath:directory.path isDirectory:&isDirectory] ||
        !isDirectory || ![fm isReadableFileAtPath:directory.path]) {
        return ^NSDictionary *(NSDictionary *current, NSError **error) {
            if (error) *error = [NSError errorWithDomain:@"VirtualIntelMac.Machine" code:1 userInfo:@{
                @"Setting":@"SharedFolders", NSLocalizedDescriptionKey:
                    VIMLocalized(@"vimmachine.folder-unavailable", @"The selected folder is unavailable. Choose an accessible folder.")}];
            return nil;
        };
    }
    NSString *name = [[directory.lastPathComponent componentsSeparatedByCharactersInSet:
        [NSCharacterSet characterSetWithCharactersInString:@"/\\:\0"]] componentsJoinedByString:@"-"];
    if (!name.length || [name isEqual:@"."] || [name isEqual:@".."]) name = @"SharedFolder";
    return ^NSDictionary *(NSDictionary *current, NSError **error) {
        NSArray *entries = current[@"SharedFolders"] ?: @[];
        if (![entries isKindOfClass:NSArray.class]) return VIMCollectionConflict(@"SharedFolders", error);
        NSMutableSet *used = [NSMutableSet set];
        for (NSDictionary *entry in entries) {
            if (![entry isKindOfClass:NSDictionary.class] || ![entry[@"Name"] isKindOfClass:NSString.class])
                return VIMCollectionConflict(@"SharedFolders", error);
            if ([entry[@"Path"] isKindOfClass:NSString.class] && [entry[@"Path"] isEqualToString:directory.path])
                return @{};
            [used addObject:VIMShareNameKey(entry[@"Name"])];
        }
        NSString *unique = name;
        for (NSUInteger suffix = 2; [used containsObject:VIMShareNameKey(unique)]; suffix++)
            unique = [NSString stringWithFormat:@"%@-%lu", name, (unsigned long)suffix];
        NSDictionary *entry = @{@"Name":unique, @"Path":directory.path, @"ReadOnly":@NO};
        return @{@"SharedFolders":[entries arrayByAddingObject:entry]};
    };
}

static inline VIMCollectionEdit VIMChangeSharedFolder(NSDictionary *expected, NSNumber * _Nullable readOnly) {
    return VIMNamedItemEdit(@"SharedFolders", @[], expected, readOnly ? @{@"ReadOnly":readOnly} : nil);
}

// Pending values can be malformed. Avoid subscripting or trimming a broken
// array in the slot helpers. The resulting changes still pass field validation.
static inline BOOL VIMImageSlotReadable(NSDictionary *current, NSUInteger slot) {
    if (!slot) return !current[@"OpticalMedia"] || [current[@"OpticalMedia"] isKindOfClass:NSString.class];
    NSArray *more = current[@"AdditionalMedia"] ?: @[];
    if (slot >= VIMImageSlotCount || ![more isKindOfClass:NSArray.class] || more.count >= VIMImageSlotCount) return NO;
    for (id path in more) if (![path isKindOfClass:NSString.class]) return NO;
    return YES;
}

static inline VIMCollectionEdit VIMImageSlotEdit(NSUInteger slot, NSString *expected, NSString *path) {
    return ^NSDictionary *(NSDictionary *current, NSError **error) {
        if (!VIMImageSlotReadable(current, slot) || ![VIMImageSlotPath(current, slot) isEqual:expected])
            return VIMCollectionConflict(slot ? @"AdditionalMedia" : @"OpticalMedia", error);
        return VIMImageSlotSettings(current, slot, path);
    };
}

static inline VIMCollectionEdit VIMForgetImages(NSDictionary<NSNumber *, NSString *> *removed) {
    return ^NSDictionary *(NSDictionary *current, NSError **error) {
        for (NSNumber *index in removed)
            if (!VIMImageSlotReadable(current, index.unsignedIntegerValue))
                return VIMCollectionConflict(index.unsignedIntegerValue ? @"AdditionalMedia" : @"OpticalMedia", error);
        return VIMImageClearedSelections(current, removed);
    };
}

NS_ASSUME_NONNULL_END
