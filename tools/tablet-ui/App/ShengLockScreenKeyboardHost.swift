// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lock-screen keyboard hosting for ShengTabletUI.
//
// Ported from the OPPO Pad Mini lock-screen keyboard (GuangYiDing/OPPO-Pad-Mini-macOS-Release,
// BSD-2-Clause-Patent), which is written for UniXNU and verified working there.
//
// The lock screen is a separate window space, so the keyboard panel cannot appear over it
// no matter how high its window level is. This controller hosts the panel in that space via
// OPDLockScreenSpaceController (VoiceOver's AXVMutableWindowSpace), and follows OPPO's
// placement rules:
//
//   * on lock   — host the keyboard in the native lock space
//   * on unlock — leave the lock space again, or the keyboard stays trapped there and
//                 desktop summoning silently breaks
//
// Unlike OPPO's version this does not depend on OPDUnlock (its own unlock daemon), which
// does not exist on sheng: we always prefer the native Aqua lock screen.

import AppKit
import Foundation

/// Decides where the keyboard lives while the screen is locked.
public enum ShengLockKeyboardPlacement {
    /// Host our keyboard in the native lock space.
    case hostInNativeLockSpace
    /// Already hosted; a repeated lock notification must not collapse it.
    case alreadyHosted
    /// Session state not yet known; do nothing rather than guess.
    case blocked

    /// Pure routing for one lock notification.
    public static func onSessionLocked(alreadyHosted: Bool) -> ShengLockKeyboardPlacement {
        alreadyHosted ? .alreadyHosted : .hostInNativeLockSpace
    }
}

/// True when a lock-space host must be torn down because the session is verifiably
/// on-console and unlocked. An unlock notification can be dropped (sleep/wake, off-console
/// switch), which would otherwise leave the keyboard permanently hosted in the private
/// lock-screen space and silently break desktop summoning.
public enum ShengLockScreenHostReconcile {
    public static func shouldLeave(lockActive: Bool, onConsole: Bool, screenIsLocked: Bool) -> Bool {
        lockActive && onConsole && !screenIsLocked
    }
}

/// Owns the lock-screen window space and the panel hosted in it.
///
/// All entry points are main-thread only (AppKit).
@MainActor
public final class ShengLockScreenKeyboardHost {

    public private(set) var isHosted = false

    private var spaceController: OPDLockScreenSpaceController?
    private var lockPanel: NSWindow?
    private weak var keyboardContentView: NSView?
    private var lockActive = false

    public init() {}

    /// True when the private AccessibilityVisuals API is available on this system.
    public static var isSupported: Bool {
        // Probing with a throwaway controller: nil means the symbols are absent and we
        // must degrade to "no lock-screen keyboard" rather than crash.
        return OPDLockScreenSpaceController(uuid: "probe") != nil
    }

    /// Hosts `contentView` (the keyboard's view hierarchy) in the lock screen space.
    ///
    /// Returns true when the panel is attached and visible there.
    @discardableResult
    public func host(contentView: NSView, size: NSSize) -> Bool {
        guard !isHosted else { return true }

        let controller = OPDLockScreenSpaceController(uuid: "org.unixnu.sheng.lock-keyboard")
        guard let controller else {
            print("[kbd-lock] AccessibilityVisuals unavailable; no lock-screen keyboard")
            fflush(stdout)
            return false
        }

        // The panel is an AXVWindow so it can be shown inside the lock space.
        guard let panel = controller.makeWindow(withContentRect: NSRect(origin: .zero, size: size)) else {
            print("[kbd-lock] AXVWindow unavailable")
            fflush(stdout)
            return false
        }
        panel.contentView = contentView
        panel.isOpaque = false
        panel.backgroundColor = .clear
        panel.hasShadow = false
        panel.ignoresMouseEvents = false
        panel.hidesOnDeactivate = false
        panel.canBecomeVisibleWithoutLogin = true
        panel.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle]

        // Attach into the lock space, then position it so it does not cover the native
        // password field.
        //
        // The lock screen draws its password box near the bottom of the screen. OPPO's
        // keyboard (GuangYiDing/OPPO-Pad-Mini-macOS-Release, OPDLockScreenKeyboardCore.swift)
        // measures that box as fieldTop = minY + max(86, height * 0.128) and keeps its
        // surfaces clear of it. Measured on sheng, a 336 pt tall keyboard placed at y=40
        // covered the password field completely, so the keyboard is now placed directly
        // above that band and its height clamped to the space that is actually free.
        guard controller.opdAttachPanel(panel) else {
            print("[kbd-lock] opdAttachPanel failed")
            fflush(stdout)
            return false
        }
        if let screen = NSScreen.main {
            let sf = screen.frame
            // Same formula as OPPO's OPDLockScreenGeometry.fieldTop(in:).
            let fieldTop = sf.minY + max(86, (sf.height * 0.128).rounded())
            let gap: CGFloat = 6

            // Keep the keyboard at its natural size: clamping its height truncated the top
            // row of keys on sheng. Instead place it whole, directly above the password band,
            // so the field stays visible below it. If it would run off the top of the screen,
            // slide it down as far as possible while still clearing the field.
            let natural = panel.frame
            let width = min(natural.width, sf.width - 24)
            let height = natural.height
            let x = (sf.midX - width / 2).rounded()
            var y = (fieldTop + gap).rounded()
            // Do not let the keyboard run past the top of the screen.
            if y + height > sf.maxY - 8 {
                y = max(fieldTop + gap, sf.maxY - 8 - height)
            }
            panel.setFrame(NSRect(x: x, y: y, width: width, height: height), display: true)
            print("[kbd-lock] positioned above password field: fieldTop=\(fieldTop) frame=\(panel.frame) screen=\(sf)")
            fflush(stdout)
        }

        self.spaceController = controller
        self.lockPanel = panel
        self.keyboardContentView = contentView
        self.isHosted = true
        print("[kbd-lock] keyboard hosted in lock space, frame=\(panel.frame)")
        fflush(stdout)
        return true
    }

    /// Tears the panel out of the lock space. Safe to call when not hosted.
    public func leave() {
        guard isHosted else { return }
        if let panel = lockPanel {
            spaceController?.opdDetachPanel(panel)
        }
        lockPanel = nil
        keyboardContentView = nil
        spaceController = nil
        isHosted = false
        print("[kbd-lock] keyboard left the lock space")
        fflush(stdout)
    }

    /// Reconciles the host with the real session lock state: leaves the lock space when the
    /// session is verifiably unlocked. Call on unlock notifications and on wake.
    public func reconcile(screenIsLocked: Bool) {
        if ShengLockScreenHostReconcile.shouldLeave(lockActive: lockActive,
                                                   onConsole: true,
                                                   screenIsLocked: screenIsLocked) {
            leave()
        }
        lockActive = screenIsLocked
    }

    public func setLockActive(_ active: Bool) { lockActive = active }

    /// Repositions the hosted panel (e.g. when the keyboard resizes).
    public func updatePanelFrame(_ frame: NSRect) {
        lockPanel?.setFrame(frame, display: true)
    }
}
