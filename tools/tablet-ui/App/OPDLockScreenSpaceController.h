// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPDLockScreenSpaceController — host the keyboard in the native lock screen's window space.
//
// Ported from the OPPO Pad Mini implementation (GuangYiDing/OPPO-Pad-Mini-macOS-Release,
// BSD-2-Clause-Patent), which is written for UniXNU and verified working there.
//
// Why a window *space* and not a window *level*: the macOS lock screen lives in its own
// window space. A normal Aqua window cannot appear over it no matter how high its level
// is — measured on sheng with the keyboard panel at assistiveTechHighWindow (1500) and
// again at screenSaverWindow+100, the app stayed alive and kept rendering (IOConsoleLocked
// set, GPU submits continuing) while nothing was visible. The lock screen is a separate
// space, so the panel has to be attached to a space that is visible there.
//
// Apple's VoiceOver solves the same problem, and its private API is what this uses:
// AccessibilityVisuals' AXVMutableWindowSpace creates a space that automatically rises
// to the VoiceOver level in the lock screen, and AXVWindow is an NSWindow subclass that
// can be shown in it. Every private selector is checked with respondsToSelector before
// use, and failures return nil rather than raising an unrecognized-selector exception,
// so a system without these symbols degrades to "no lock-screen keyboard" instead of
// crashing the app.

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

/// Hosts windows in the native lock screen's window space.
@interface OPDLockScreenSpaceController : NSObject

/// Creates the space. `uuid` identifies this keyboard's space.
/// Returns nil when the private AccessibilityVisuals API is unavailable.
- (nullable instancetype)initWithUUID:(NSString *)uuid;

/// Creates a window that can be shown in the lock screen space.
- (nullable NSWindow *)makeWindowWithContentRect:(NSRect)rect;

/// Attaches an existing panel to the lock screen space and shows it.
- (BOOL)opdAttachPanel:(NSWindow *)panel;

/// Detaches and hides a previously attached panel.
- (void)opdDetachPanel:(NSWindow *)panel;

@end

NS_ASSUME_NONNULL_END
