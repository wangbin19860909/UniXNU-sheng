// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPDLockScreenSpaceController — see OPDLockScreenSpaceController.h for why a window
// space (not a window level) is what makes the keyboard visible over the lock screen.
//
// Ported from the OPPO Pad Mini implementation (GuangYiDing/OPPO-Pad-Mini-macOS-Release,
// BSD-2-Clause-Patent). Verified working on UniXNU there.

#import "OPDLockScreenSpaceController.h"
#import <dlfcn.h>
#import <objc/message.h>

@interface OPDLockScreenSpaceController ()
@property (nonatomic, strong) id space;
@end

@implementation OPDLockScreenSpaceController

- (nullable instancetype)initWithUUID:(NSString *)uuid {
    self = [super init];
    if (!self) return nil;

    void *framework = dlopen(
        "/System/Library/PrivateFrameworks/AccessibilitySupport.framework/Versions/A/"
        "Frameworks/AccessibilityVisuals.framework/AccessibilityVisuals",
        RTLD_LAZY);
    if (!framework) return nil;

    Class mutableSpaceClass = NSClassFromString(@"AXVMutableWindowSpace");
    SEL spaceWithUUID = sel_registerName("spaceWithUUID:");
    // Verify every private selector before messaging it: a missing selector must
    // fail cleanly instead of raising an unrecognized-selector exception.
    if (!mutableSpaceClass || ![mutableSpaceClass respondsToSelector:spaceWithUUID]) return nil;
    id space = ((id (*)(id, SEL, id))objc_msgSend)(mutableSpaceClass, spaceWithUUID, uuid);
    if (!space) return nil;

    SEL setLevel = sel_registerName("setLevel:");
    SEL setAutoRise = sel_registerName("setAutomaticallyRiseToVoiceOverLevelInLockScreen:");
    SEL show = sel_registerName("show");
    if (![space respondsToSelector:setLevel] ||
        ![space respondsToSelector:setAutoRise] ||
        ![space respondsToSelector:show]) return nil;
    @try {
        ((void (*)(id, SEL, unsigned long long))objc_msgSend)(space, setLevel, 6ULL);
        ((void (*)(id, SEL, BOOL))objc_msgSend)(space, setAutoRise, YES);
        ((void (*)(id, SEL))objc_msgSend)(space, show);
    } @catch (NSException *exception) {
        NSLog(@"[kbd-lock-space] space setup failed: %s",
              exception.reason.UTF8String ?: "unknown");
        return nil;
    }
    self.space = space;
    return self;
}

- (nullable NSWindow *)makeWindowWithContentRect:(NSRect)rect {
    Class windowClass = NSClassFromString(@"AXVWindow");
    if (!windowClass || ![windowClass isSubclassOfClass:[NSWindow class]]) return nil;
    NSWindow *window = (NSWindow *)[[windowClass alloc]
        initWithContentRect:rect
                  styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                    backing:NSBackingStoreBuffered
                      defer:NO];
    window.canBecomeVisibleWithoutLogin = YES;
    window.hidesOnDeactivate = NO;
    return window;
}

- (BOOL)opdAttachPanel:(NSWindow *)window {
    if (!self.space || !window) return NO;
    SEL addWindow = sel_registerName("addWindow:");
    SEL show = sel_registerName("show");
    SEL removeWindow = sel_registerName("removeWindow:");
    if (![self.space respondsToSelector:addWindow] || ![window respondsToSelector:show]) return NO;
    @try {
        ((void (*)(id, SEL, id))objc_msgSend)(self.space, addWindow, window);
        ((void (*)(id, SEL))objc_msgSend)(window, show);
        return YES;
    } @catch (NSException *exception) {
        // A throw after addWindow: leaves the window registered in the space;
        // roll back so a later retry does not double-add.
        @try {
            if ([self.space respondsToSelector:removeWindow]) {
                ((void (*)(id, SEL, id))objc_msgSend)(self.space, removeWindow, window);
            }
        } @catch (NSException *ignored) {}
        NSLog(@"[kbd-lock-space] addWindow failed: %s",
              exception.reason.UTF8String ?: "unknown");
        return NO;
    }
}

- (void)opdDetachPanel:(NSWindow *)window {
    if (!self.space || !window) return;
    @try {
        SEL removeWindow = sel_registerName("removeWindow:");
        if ([self.space respondsToSelector:removeWindow]) {
            ((void (*)(id, SEL, id))objc_msgSend)(self.space, removeWindow, window);
        }
        SEL hide = sel_registerName("hide");
        if ([window respondsToSelector:hide]) {
            ((void (*)(id, SEL))objc_msgSend)(window, hide);
        }
    } @catch (NSException *exception) {
        NSLog(@"[kbd-lock-space] removeWindow failed: %s",
              exception.reason.UTF8String ?: "unknown");
    }
}

@end
