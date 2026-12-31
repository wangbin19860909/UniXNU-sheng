// SPDX-License-Identifier: BSD-2-Clause-Patent
// Virtual keyboard HID device for sheng (Xiaomi Pad 6S Pro, SM8550).
//
// ShengVkbdDevice is an IOHIDDevice that publishes:
//   1. A 6KRO keyboard collection (report ID 1) + Consumer Control (report ID 2)
//   2. A vendor-defined control channel (UsagePage 0xFF00 / Usage 0x01,
//      Feature Report ID 7, 12 bytes) through which userland injects key reports
//      via IOHIDDeviceSetReport(kIOHIDReportTypeFeature).
//
// The inject protocol is wire-compatible with OPPO Pad Mini's Opd2515KbdProto.h
// (BSD-2-Clause-Patent, GuangYiDing/OPPO-Pad-Mini-macOS-Release) so the
// ShengTabletUI keyboard engine can be shared with minimal changes:
//   packet[0] = 0x07                     report ID
//   packet[1] = (ver<<4)|op              ver=1; op: 1=key state, 2=consumer tap,
//                                         3=clear all, 4=direct rect,
//                                         5=user input ping, 6=curtain lock
//   packet[2] = mods                     modifier bitmask (op 1)
//   packet[3..8] = keys[6]               6KRO usages (op 1)
//   packet[9..10] = consumerUsage le16   (op 2)
//   packet[11] = checksum                XOR of packet[0..10], seed 0x5A
//
// Registered from HidInputProbe.cpp with the same preModLoad/postModLoad
// factory pattern as NativeHidInput (sheng_vkbd_static_init + sheng_vkbd_allocate).

// Kernel headers: every type this file names must be included directly. The host
// test harness mocks them all through one header, so a missing include there would
// only surface in the real kernel build.
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IORegistryEntry.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSIterator.h>
#include <pexpert/pexpert.h>
#include <string.h>

// ---- HID report descriptors -------------------------------------------------
//
// Report 1: boot keyboard (8 modifiers + 1 reserved + 6 keycodes = 8 bytes).
// Report 2: consumer control (4 button bits: Home/Power/Vol+/Vol-).
// Report 7: vendor control, 11 data bytes + 1 report ID = 12 bytes, Feature.

static const unsigned char kVkbdDescriptor[] = {
    // Keyboard Application collection (UsagePage Generic Desktop, Usage Keyboard)
    0x05, 0x01,        // Usage Page (Generic Desktop)
    0x09, 0x06,        // Usage (Keyboard)
    0xa1, 0x01,        // Collection (Application)
    0x85, 0x01,        //   Report ID (1)
    // Modifier keys (8 bits): Left/Right Ctrl/Shift/Alt/GUI
    0x05, 0x07,        //   Usage Page (Key Codes)
    0x19, 0xe0,        //   Usage Minimum (224)
    0x29, 0xe7,        //   Usage Maximum (231)
    0x15, 0x00,        //   Logical Minimum (0)
    0x25, 0x01,        //   Logical Maximum (1)
    0x75, 0x01,        //   Report Size (1)
    0x95, 0x08,        //   Report Count (8)
    0x81, 0x02,        //   Input (Data, Var, Abs)
    0x75, 0x08,        //   Report Size (8)
    0x95, 0x01,        //   Report Count (1)
    0x81, 0x03,        //   Input (Const, Var, Abs)  -- reserved byte
    // Keycodes (6 bytes)
    0x19, 0x00,        //   Usage Minimum (0)
    0x29, 0x65,        //   Usage Maximum (101)
    0x15, 0x00,        //   Logical Minimum (0)
    0x25, 0x65,        //   Logical Maximum (101)
    0x75, 0x08,        //   Report Size (8)
    0x95, 0x06,        //   Report Count (6)
    0x81, 0x00,        //   Input (Data, Array, Abs)
    0xc0,              // End Collection

    // Consumer Control Application collection (UsagePage Consumer, Usage Consumer Control)
    0x05, 0x0c,        // Usage Page (Consumer)
    0x09, 0x01,        // Usage (Consumer Control)
    0xa1, 0x01,        // Collection (Application)
    0x85, 0x02,        //   Report ID (2)
    0x09, 0x40,        //   Usage (Menu / Home)
    0x09, 0x30,        //   Usage (Power)
    0x09, 0xe9,        //   Usage (Volume Increment)
    0x09, 0xea,        //   Usage (Volume Decrement)
    0x15, 0x00,        //   Logical Minimum (0)
    0x25, 0x01,        //   Logical Maximum (1)
    0x75, 0x01,        //   Report Size (1)
    0x95, 0x04,        //   Report Count (4)
    0x81, 0x02,        //   Input (Data, Var, Abs)
    0x75, 0x04,        //   Report Size (4)
    0x95, 0x01,        //   Report Count (1)
    0x81, 0x03,        //   Input (Const, Var, Abs)
    0xc0,              // End Collection

    // Vendor-defined control channel (UsagePage 0xFF00, Usage 0x01)
    // Report ID 7: 11 data bytes, Feature report — keyboard injection from userland.
    0x06, 0x00, 0xff,  // Usage Page (Vendor Defined 0xFF00)
    0x09, 0x01,        // Usage (0x01 - Virtual Keyboard Control)
    0xa1, 0x01,        // Collection (Application)
    0x85, 0x07,        //   Report ID (7)
    0x09, 0x03,        //   Usage (0x03 - Virtual Keyboard Inject)
    0x15, 0x00,        //   Logical Minimum (0)
    0x26, 0xff, 0x00,  //   Logical Maximum (255)
    0x75, 0x08,        //   Report Size (8)
    0x95, 0x0b,        //   Report Count (11)
    0xb1, 0x02,        //   Feature (Data, Var, Abs)
    0xc0               // End Collection
};

// ---- Inject protocol (wire-compatible with Opd2515KbdProto.h) --------------

namespace vkbd {

constexpr uint8_t  kInjectReportId    = 0x07;
constexpr uint32_t kInjectReportLen   = 12;   // [id=7, ver|op, payload(9), csum]
constexpr uint8_t  kInjectVersion     = 1;
constexpr uint8_t  kMaxKeys           = 6;
constexpr uint8_t  kChecksumSeed      = 0x5A;
constexpr uint32_t kWatchdogTimeoutMs = 3000;
constexpr uint16_t kMaxConsumerUsage  = 0x03FF;

enum InjectOp : uint8_t {
    kOpSetKeyState    = 1,   // mods + keys[6]
    kOpConsumerTap    = 2,   // consumer usage le16 in bytes[9..10]
    kOpClearAll       = 3,   // release all modifiers & keys
    kOpSetDirectRect  = 4,   // direct-touch rect (accepted, no-op on sheng)
    kOpUserInputPing  = 5,   // activity ping, no key side effects
    kOpSetCurtainLock = 6,   // curtain lock flag (accepted, no-op on sheng)
};

// XOR checksum over bytes[0..10] with seed 0x5A.
inline uint8_t checksum(const uint8_t *buf) {
    uint8_t x = kChecksumSeed;
    for (unsigned i = 0; i < kInjectReportLen - 1; ++i) x ^= buf[i];
    return x;
}

inline bool isValidKeyUsage(uint8_t usage) {
    // USB HID Usage Page 0x07: 0x04..0xDF are real keys (0x01..0x03 are error codes).
    return usage >= 0x04 && usage <= 0xDF;
}

// Normalize, filter illegal usages, deduplicate a key array into out[6],
// tightly packed from index 0 with trailing zeros. Returns the count.
inline unsigned normalizeKeyArray(const uint8_t *in, unsigned inCount, uint8_t out[kMaxKeys]) {
    memset(out, 0, kMaxKeys);
    if (!in || inCount == 0) return 0;
    unsigned n = 0;
    for (unsigned i = 0; i < inCount && n < kMaxKeys; ++i) {
        const uint8_t u = in[i];
        if (!isValidKeyUsage(u)) continue;
        bool dup = false;
        for (unsigned j = 0; j < n; ++j) { if (out[j] == u) { dup = true; break; } }
        if (!dup) out[n++] = u;
    }
    return n;
}

}  // namespace vkbd

// Diagnostic counters (readable from userland via IORegistry).
extern "C" { volatile int32_t native_vkbd_stats[8]; }
// [0] device started, [1] inject reports received, [2] inject reports applied,
// [3] checksum failures, [4] bad-length/invalid reports, [5] watchdog releases,
// [6] last op, [7] last result

// ---- ShengVkbdDevice --------------------------------------------------------

class ShengVkbdDevice : public IOHIDDevice {
    OSDeclareDefaultStructors(ShengVkbdDevice)

    IOWorkLoop         *inputLoop    = nullptr;
    IOCommandGate      *gate         = nullptr;
    bool                gateAdded    = false;
    IOTimerEventSource *watchdog     = nullptr;
    uint8_t             heldMods     = 0;                  // modifier bitmask
    uint8_t             heldKeys[vkbd::kMaxKeys] = {};    // 6KRO usages, packed
    uint8_t             heldConsumer = 0;                  // report 2 bits

    // Submit a keyboard input report (report ID 1) to the HID event system.
    // Only ever called from the work loop context (gate->runAction or the timer):
    // handleReport must run there, and heldMods/heldKeys are shared with the watchdog.
    IOReturn submitKeyboardReport() {
        if (!hasEventDriverCached()) return kIOReturnNotReady;
        unsigned char report[9];
        report[0] = 1;              // report ID 1
        report[1] = heldMods;
        report[2] = 0;              // reserved
        memcpy(report + 3, heldKeys, vkbd::kMaxKeys);
        IOBufferMemoryDescriptor *buffer =
            IOBufferMemoryDescriptor::withBytes(report, sizeof(report), kIODirectionNone);
        IOReturn result = buffer ? handleReport(buffer, kIOHIDReportTypeInput, 0) : kIOReturnNoMemory;
        OSSafeReleaseNULL(buffer);
        return result;
    }

    IOReturn submitConsumerReport() {
        if (!hasEventDriverCached()) return kIOReturnNotReady;
        unsigned char report[2] = {2, heldConsumer};
        IOBufferMemoryDescriptor *buffer =
            IOBufferMemoryDescriptor::withBytes(report, sizeof(report), kIODirectionNone);
        IOReturn result = buffer ? handleReport(buffer, kIOHIDReportTypeInput, 0) : kIOReturnNoMemory;
        OSSafeReleaseNULL(buffer);
        return result;
    }

    // 3-second stuck-key watchdog: release all keys if no new inject arrives.
    static void watchdogTick(OSObject *owner, IOTimerEventSource *src) {
        ShengVkbdDevice *self = OSDynamicCast(ShengVkbdDevice, owner);
        if (!self) return;
        bool any = (self->heldMods != 0) || (self->heldConsumer != 0);
        for (unsigned i = 0; i < vkbd::kMaxKeys; ++i) any |= (self->heldKeys[i] != 0);
        if (!any) return;
        self->heldMods = 0;
        memset(self->heldKeys, 0, sizeof(self->heldKeys));
        self->heldConsumer = 0;
        self->submitKeyboardReport();
        self->submitConsumerReport();
        native_vkbd_stats[5] = native_vkbd_stats[5] + 1;   // watchdog releases
        if (src) src->setTimeoutMS(vkbd::kWatchdogTimeoutMs);
    }

    bool hasEventDriverCached() {
        if (!eventDriverFound) {
            IORegistryEntry *driver = eventDriver(registryEntry(), 4);
            eventDriverFound = (driver != nullptr);
        }
        return eventDriverFound;
    }
    // In the kernel IOHIDDevice is itself an IORegistryEntry; the host test harness
    // mixes the registry surface in separately. Both cases are covered here.
#if defined(SHENG_VKBD_HOST_TEST)
    IORegistryEntry *registryEntry() { return &registry; }
#else
    IORegistryEntry *registryEntry() { return this; }
#endif
    bool eventDriverFound = false;

    static IORegistryEntry *eventDriver(IORegistryEntry *parent, unsigned depth) {
        if (!depth) return nullptr;
        OSIterator *it = parent->getChildIterator(gIOServicePlane);
        if (!it) return nullptr;
        IORegistryEntry *found = nullptr;
        while (OSObject *child = it->getNextObject()) {
            IORegistryEntry *entry = OSDynamicCast(IORegistryEntry, child);
            if (!entry) continue;
            found = entry->metaCast("IOHIDEventDriver") ? entry : eventDriver(entry, depth - 1);
            if (found) break;
        }
        it->release();
        return found;
    }

    // Apply one injected control report. Runs in the work loop context: setReport hops
    // here through the command gate, so held-key state and handleReport are serialised
    // with the watchdog timer.
    IOReturn applyInjectReport(const uint8_t *in, IOByteCount length) {
        // IOHIDDeviceSetReport may deliver the report body without the leading report ID
        // byte (the ID is passed separately in its own parameter), so both lengths are
        // legal — exactly as OPPO's Opd2515TouchHid.cpp handleKbdInjectSetReport does:
        //   12 bytes: [id=7, ver|op, payload(9), csum]
        //   11 bytes: [ver|op, payload(9), csum]  -> the report ID was stripped, re-add it
        uint8_t pkt[vkbd::kInjectReportLen] = {};
        if (length >= sizeof(pkt)) {
            memcpy(pkt, in, sizeof(pkt));
        } else if (length == sizeof(pkt) - 1) {
            pkt[0] = vkbd::kInjectReportId;
            memcpy(pkt + 1, in, sizeof(pkt) - 1);
        } else {
            native_vkbd_stats[4] = native_vkbd_stats[4] + 1;   // bad length
            return kIOReturnBadArgument;
        }
        if (pkt[0] != vkbd::kInjectReportId) {
            native_vkbd_stats[4] = native_vkbd_stats[4] + 1;
            return kIOReturnBadArgument;
        }
        if (vkbd::checksum(pkt) != pkt[vkbd::kInjectReportLen - 1]) {
            native_vkbd_stats[3] = native_vkbd_stats[3] + 1;   // checksum failure
            return kIOReturnBadArgument;
        }
        const uint8_t ver = static_cast<uint8_t>((pkt[1] >> 4) & 0x0f);
        const uint8_t op  = static_cast<uint8_t>(pkt[1] & 0x0f);
        if (ver != vkbd::kInjectVersion) {
            native_vkbd_stats[4] = native_vkbd_stats[4] + 1;
            return kIOReturnBadArgument;
        }
        native_vkbd_stats[6] = op;

        switch (op) {
        case vkbd::kOpSetKeyState: {
            // Reject illegal HID error codes (0x01..0x03) if present.
            for (unsigned i = 0; i < vkbd::kMaxKeys; ++i) {
                const uint8_t u = pkt[3 + i];
                if (u != 0 && !vkbd::isValidKeyUsage(u)) {
                    native_vkbd_stats[4] = native_vkbd_stats[4] + 1;
                    return kIOReturnBadArgument;
                }
            }
            heldMods = pkt[2];
            vkbd::normalizeKeyArray(pkt + 3, vkbd::kMaxKeys, heldKeys);
            IOReturn r = submitKeyboardReport();
            native_vkbd_stats[7] = r;
            if (r == kIOReturnSuccess) native_vkbd_stats[2] = native_vkbd_stats[2] + 1;
            if (watchdog) watchdog->setTimeoutMS(vkbd::kWatchdogTimeoutMs);
            return r;
        }
        case vkbd::kOpConsumerTap: {
            const uint16_t cu = static_cast<uint16_t>(
                static_cast<uint32_t>(pkt[9]) | (static_cast<uint32_t>(pkt[10]) << 8));
            if (cu == 0 || cu > vkbd::kMaxConsumerUsage) {
                native_vkbd_stats[4] = native_vkbd_stats[4] + 1;
                return kIOReturnBadArgument;
            }
            // Map well-known consumer usages to report 2 bits (Home/Power/Vol+/Vol-),
            // then send a tap (press + release).
            uint8_t bit = 0;
            switch (cu) {
            case 0x0040: bit = 0x01; break;   // Menu / Home
            case 0x0030: bit = 0x02; break;   // Power
            case 0x00e9: bit = 0x04; break;   // Volume Increment
            case 0x00ea: bit = 0x08; break;   // Volume Decrement
            default:     bit = 0x00; break;   // unsupported consumer usage
            }
            heldConsumer = bit;
            submitConsumerReport();
            heldConsumer = 0;
            IOReturn r = submitConsumerReport();
            native_vkbd_stats[7] = r;
            if (r == kIOReturnSuccess) native_vkbd_stats[2] = native_vkbd_stats[2] + 1;
            if (watchdog) watchdog->setTimeoutMS(vkbd::kWatchdogTimeoutMs);
            return r;
        }
        case vkbd::kOpClearAll: {
            heldMods = 0;
            memset(heldKeys, 0, sizeof(heldKeys));
            heldConsumer = 0;
            submitKeyboardReport();
            submitConsumerReport();
            native_vkbd_stats[2] = native_vkbd_stats[2] + 1;
            if (watchdog) watchdog->setTimeoutMS(vkbd::kWatchdogTimeoutMs);
            return kIOReturnSuccess;
        }
        case vkbd::kOpSetDirectRect:
        case vkbd::kOpSetCurtainLock: {
            // Accepted for wire compatibility; direct-touch rect and curtain lock
            // are GT9966 features and have no effect on the NT36532 sheng panel.
            native_vkbd_stats[2] = native_vkbd_stats[2] + 1;
            return kIOReturnSuccess;
        }
        case vkbd::kOpUserInputPing: {
            // Activity ping: refresh the watchdog, no key side effects.
            native_vkbd_stats[2] = native_vkbd_stats[2] + 1;
            if (watchdog) watchdog->setTimeoutMS(vkbd::kWatchdogTimeoutMs);
            return kIOReturnSuccess;
        }
        default:
            native_vkbd_stats[4] = native_vkbd_stats[4] + 1;
            return kIOReturnUnsupported;
        }
    }

public:
    using IOHIDDevice::getReport;
    using IOHIDDevice::setReport;

    IOWorkLoop *getWorkLoop() const override { return inputLoop; }

    // Test/diagnostic access to the watchdog timer source.
    IOTimerEventSource *watchdogSource() const { return watchdog; }

    OSString *newTransportString() const override { return OSString::withCString("Virtual"); }
    // VID/PID match the OPPO Pad Mini control device (0x27c6:0x9969) so the OPD2515
    // userland keyboard bridge (OPDHidBridge.mm, BSD-2-Clause-Patent) attaches to this
    // device unchanged: it matches VendorID 0x27c6 / ProductID 0x9969 and writes
    // Feature Report ID 7 with the Opd2515KbdProto.h inject protocol.
    // The product string names this device honestly. The VID/PID below are deliberately
    // the OPPO Pad Mini control device's (0x27c6:0x9969) because that is the identity the
    // shared OPD2515 userland keyboard bridge matches on; renaming the product does not
    // affect that matching, which is by VID/PID only.
    OSString *newProductString()  const override { return OSString::withCString("Sheng Virtual Keyboard"); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(0x27c6ULL, 32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(0x9969ULL, 32); }

    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        *out = IOBufferMemoryDescriptor::withBytes(kVkbdDescriptor, sizeof(kVkbdDescriptor), kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }

    // Feature report read: return the current held key state (report ID 7).
    IOReturn getReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override {
        if (!report || type != kIOHIDReportTypeFeature) return kIOReturnUnsupported;
        const uint8_t id = static_cast<uint8_t>(options & 0xff);
        if (id != vkbd::kInjectReportId) return kIOReturnUnsupported;
        uint8_t bytes[vkbd::kInjectReportLen] = {};
        bytes[0] = vkbd::kInjectReportId;
        bytes[1] = static_cast<uint8_t>((vkbd::kInjectVersion << 4) | vkbd::kOpSetKeyState);
        bytes[2] = heldMods;
        memcpy(bytes + 3, heldKeys, vkbd::kMaxKeys);
        bytes[vkbd::kInjectReportLen - 1] = vkbd::checksum(bytes);
        return report->writeBytes(0, bytes, sizeof(bytes)) == sizeof(bytes) ? kIOReturnSuccess : kIOReturnNoSpace;
    }

    // Work-loop action wrapper: applies one inject packet in the work loop context.
    // `bytes` points at a caller-owned copy that outlives the action (runAction is synchronous).
    static IOReturn injectAction(OSObject *owner, void *bytes, void *length, void *, void *) {
        ShengVkbdDevice *self = OSDynamicCast(ShengVkbdDevice, owner);
        if (!self) return kIOReturnSuccess;
        return self->applyInjectReport(static_cast<const uint8_t *>(bytes),
                                       static_cast<IOByteCount>(reinterpret_cast<uintptr_t>(length)));
    }

    // Feature report write: userland injects key reports here.
    // IOHIDDeviceSetReport calls this from an arbitrary thread, while the held-key state
    // and handleReport belong to the work loop. Copy the packet and hop onto the work loop
    // through the command gate (the same pattern KeyboardCover.cpp uses).
    IOReturn setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits) override {
        if (!report || type != kIOHIDReportTypeFeature) return kIOReturnUnsupported;
        uint8_t bytes[vkbd::kInjectReportLen] = {};
        const IOByteCount length = report->readBytes(0, bytes, sizeof(bytes));
        native_vkbd_stats[1] = native_vkbd_stats[1] + 1;   // inject reports received
        if (!gate) return kIOReturnNotReady;
        return gate->runAction(&ShengVkbdDevice::injectAction, bytes,
                               reinterpret_cast<void *>(static_cast<uintptr_t>(length)));
    }

    bool start(IOService *provider) override {
        inputLoop = IOWorkLoop::workLoop();
        if (!inputLoop) return false;
        gate = IOCommandGate::commandGate(this);
        if (!gate || inputLoop->addEventSource(gate) != kIOReturnSuccess) {
            OSSafeReleaseNULL(gate);
            return false;
        }
        gateAdded = true;
        // The generic HID event personality, as for any keyboard. Built-In is deliberately
        // left unset: Apple's TopCase keyboard mapper rewrites key layouts for devices
        // marked built-in, which would corrupt the usages injected by the on-screen
        // keyboard. (Same reasoning as KeyboardCover.cpp's ShengKeyboardCover, and as
        // NativeHidInput.cpp's keyboard device, which only sets Built-In for touch.)
        // The generic HID event personality, as for any keyboard. This is exactly what
        // the working keyboard devices on this system set (NativeHidInput.cpp's keyboard
        // and KeyboardCover.cpp's ShengKeyboardCover): HIDDefaultBehavior only.
        //
        // Two deliberate omissions, both following those same devices:
        //   * Built-In stays unset — Apple's TopCase keyboard mapper rewrites key layouts
        //     for devices marked built-in, which would corrupt the injected usages.
        //   * PrimaryUsagePage/PrimaryUsage stay unset — the report descriptor already
        //     declares the Keyboard collection, and forcing those properties makes macOS
        //     treat the device as a newly attached keyboard (Keyboard Setup Assistant).
        if (!setProperty("HIDDefaultBehavior", true)) {
            stop(provider);
            return false;
        }
        // Transport is reported through newTransportString() ("Virtual").
        if (!IOHIDDevice::start(provider)) {
            stop(provider);
            return false;
        }
        watchdog = IOTimerEventSource::timerEventSource(this, watchdogTick);
        if (!watchdog || inputLoop->addEventSource(watchdog) != kIOReturnSuccess) {
            OSSafeReleaseNULL(watchdog);
            IOHIDDevice::stop(provider);
            stop(provider);
            return false;
        }
        watchdog->setTimeoutMS(vkbd::kWatchdogTimeoutMs);
        native_vkbd_stats[0] = native_vkbd_stats[0] + 1;   // device started
        return true;
    }

    void stop(IOService *provider) override {
        if (watchdog) {
            watchdog->cancelTimeout();
            inputLoop->removeEventSource(watchdog);
            OSSafeReleaseNULL(watchdog);
        }
        if (gateAdded) {
            inputLoop->removeEventSource(gate);
            gateAdded = false;
        }
        IOHIDDevice::stop(provider);
    }

    void free() override {
        OSSafeReleaseNULL(gate);
        OSSafeReleaseNULL(inputLoop);
        IOHIDDevice::free();
    }
};

OSDefineMetaClassAndStructors(ShengVkbdDevice, IOHIDDevice)

extern "C" IOService *sheng_vkbd_allocate(void) { return new ShengVkbdDevice; }
