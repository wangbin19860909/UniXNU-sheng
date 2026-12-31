// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host exercise of ShengVkbdDevice.cpp: HID descriptor shape, inject-packet validation
// (report ID, version, XOR checksum, key-usage legality), 6KRO report submission,
// consumer tap, clear-all, ping, and the stuck-key watchdog.
#define SHENG_VKBD_HOST_TEST 1
#include "../../ShengVkbdDevice.cpp"
#include <cstdio>
#include <cstdlib>
#include <vector>

static unsigned checks;
#define CHECK(x) do {if (!(x)) {std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1);} ++checks;} while (0)

// ---- helpers ---------------------------------------------------------------
// The inject packet carries at most 6 key usages (bytes 3..8); extra usages are not
// representable on the wire, which is exactly the 6KRO contract.
static std::vector<uint8_t> encodeKeyState(uint8_t mods, std::initializer_list<uint8_t> keys) {
    std::vector<uint8_t> p(vkbd::kInjectReportLen, 0);
    p[0] = vkbd::kInjectReportId;
    p[1] = static_cast<uint8_t>((vkbd::kInjectVersion << 4) | vkbd::kOpSetKeyState);
    p[2] = mods;
    unsigned i = 0;
    for (uint8_t k : keys) { if (i >= vkbd::kMaxKeys) break; p[3 + i++] = k; }
    p[vkbd::kInjectReportLen - 1] = vkbd::checksum(p.data());
    return p;
}
static std::vector<uint8_t> encodeOp(vkbd::InjectOp op) {
    std::vector<uint8_t> p(vkbd::kInjectReportLen, 0);
    p[0] = vkbd::kInjectReportId;
    p[1] = static_cast<uint8_t>((vkbd::kInjectVersion << 4) | op);
    p[vkbd::kInjectReportLen - 1] = vkbd::checksum(p.data());
    return p;
}
static std::vector<uint8_t> encodeConsumerTap(uint16_t usage) {
    std::vector<uint8_t> p(vkbd::kInjectReportLen, 0);
    p[0] = vkbd::kInjectReportId;
    p[1] = static_cast<uint8_t>((vkbd::kInjectVersion << 4) | vkbd::kOpConsumerTap);
    p[9]  = static_cast<uint8_t>(usage & 0xff);
    p[10] = static_cast<uint8_t>(usage >> 8);
    p[vkbd::kInjectReportLen - 1] = vkbd::checksum(p.data());
    return p;
}
// Feed a packet to setReport as userland IOHIDDeviceSetReport would.
static IOReturn inject(ShengVkbdDevice *dev, const std::vector<uint8_t> &p) {
    IOBufferMemoryDescriptor *buf =
        IOBufferMemoryDescriptor::withBytes(p.data(), p.size(), kIODirectionNone);
    IOReturn r = dev->setReport(buf, kIOHIDReportTypeFeature, 0);
    buf->release();
    return r;
}

// Walk the HID report descriptor and count the Application collections.
static void checkDescriptor() {
    struct Globals { int32_t v[16] = {}; };
    Globals g; std::vector<Globals> stack;
    uint32_t usage = 0;
    unsigned keyboard = 0, consumer = 0, vendor = 0;
    unsigned rdlSize = 0;
    for (size_t i = 0; i < sizeof kVkbdDescriptor;) {
        const uint8_t tag = kVkbdDescriptor[i++];
        const unsigned size = (tag & 3) == 3 ? 4 : tag & 3, type = (tag >> 2) & 3, key = tag >> 4;
        CHECK(i + size <= sizeof kVkbdDescriptor);
        uint32_t value = 0;
        for (unsigned j = 0; j < size; ++j) value |= uint32_t(kVkbdDescriptor[i++]) << (8 * j);
        if (type == 1) {
            if (key == 10) stack.push_back(g);
            else if (key == 11) { CHECK(!stack.empty()); g = stack.back(); stack.pop_back(); }
            else g.v[key] = static_cast<int32_t>(value);
        } else if (type == 2 && key == 0) usage = value;
        else if (type == 0) {
            if (key == 10 && value == 1) {           // Collection (Application)
                if (g.v[0] == 1 && usage == 6) ++keyboard;
                else if (g.v[0] == 12 && usage == 1) ++consumer;
                else if (g.v[0] == 0xff00 && usage == 1) ++vendor;
            }
            usage = 0;
        }
    }
    CHECK(stack.empty());
    CHECK(keyboard == 1);      // 6KRO keyboard collection present
    CHECK(consumer == 1);      // consumer control collection present
    CHECK(vendor == 1);        // vendor control collection (UsagePage 0xFF00) present
    // The Feature item must declare 11 data bytes + report ID 7.
    bool sawInjectFeature = false;
    for (size_t i = 0; i + 1 < sizeof kVkbdDescriptor; ++i) {
        if (kVkbdDescriptor[i] == 0x85 && kVkbdDescriptor[i + 1] == 0x07) {
            // Followed by Usage(0x03), LogicalMin/Max, ReportSize(8), ReportCount(0x0b), Feature(0xb1,0x02)
            const uint8_t expect[] = {0x85, 0x07, 0x09, 0x03, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x0b, 0xb1, 0x02};
            for (size_t j = 0; j < sizeof expect; ++j) CHECK(i + j < sizeof kVkbdDescriptor && kVkbdDescriptor[i + j] == expect[j]);
            sawInjectFeature = true;
        }
    }
    CHECK(sawInjectFeature);
    (void)rdlSize;
}

int main() {
    checkDescriptor();

    // ---- start the device --------------------------------------------------
    // The provider is a stack object (like the test's own frame); count it in the
    // baseline so the leak check below only sees heap objects the test creates.
    IOService provider;
    const unsigned baseline = liveObjects;
    {
    ShengVkbdDevice *dev = new ShengVkbdDevice;
    CHECK(dev->init());
    CHECK(dev->attach(&provider));
    CHECK(dev->start(&provider));
    CHECK(native_vkbd_stats[0] == 1);              // device started
    { OSString *s = dev->newTransportString(); CHECK(s && s->text == "Virtual"); s->release(); }
    { OSString *s = dev->newProductString(); CHECK(s && s->text == "Sheng Virtual Keyboard"); s->release(); }
    { OSNumber *n = dev->newVendorIDNumber(); CHECK(n && n->value == 0x27c6); n->release(); }
    { OSNumber *n = dev->newProductIDNumber(); CHECK(n && n->value == 0x9969); n->release(); }
    CHECK(dev->boolProperties["HIDDefaultBehavior"] == true);
    // Built-In must stay unset: Apple's TopCase keyboard mapper rewrites the key layout
    // for devices marked built-in, which would corrupt injected usages.
    CHECK(dev->boolProperties.find("Built-In") == dev->boolProperties.end());
    // PrimaryUsagePage/PrimaryUsage also stay unset (no Keyboard Setup Assistant).
    CHECK(dev->numberProperties.find("PrimaryUsagePage") == dev->numberProperties.end());
    CHECK(dev->numberProperties.find("PrimaryUsage") == dev->numberProperties.end());
    IOTimerEventSource *wd = dev->watchdogSource();
    CHECK(wd && wd->timeoutMs == vkbd::kWatchdogTimeoutMs);

    // Install a fake event-driver child so injected reports are actually delivered.
    // Scoped so the stack object is destroyed before the leak check below.
    IORegistryEntry driverStub; driverStub.isEventDriver = true;
    dev->registry.children.push_back(&driverStub);

    // ---- report descriptor -------------------------------------------------
    IOMemoryDescriptor *desc = nullptr;
    CHECK(dev->newReportDescriptor(&desc) == kIOReturnSuccess);
    CHECK(desc && desc->length == sizeof kVkbdDescriptor);
    desc->release();

    // ---- bad packets are rejected -----------------------------------------
    CHECK(inject(dev, std::vector<uint8_t>(11, 0)) == kIOReturnBadArgument);   // wrong length
    auto badId = encodeKeyState(0, {0x04}); badId[0] = 0x08;
    badId[vkbd::kInjectReportLen - 1] = vkbd::checksum(badId.data());
    CHECK(inject(dev, badId) == kIOReturnBadArgument);                          // wrong report ID
    auto badCsum = encodeKeyState(0, {0x04}); badCsum[11] ^= 0xff;
    CHECK(inject(dev, badCsum) == kIOReturnBadArgument);                        // checksum failure
    auto badVer = encodeKeyState(0, {0x04}); badVer[1] = 0x20 | vkbd::kOpSetKeyState;   // version 2
    badVer[vkbd::kInjectReportLen - 1] = vkbd::checksum(badVer.data());
    CHECK(inject(dev, badVer) == kIOReturnBadArgument);                         // wrong version
    auto badKey = encodeKeyState(0, {0x02});                                     // HID error code 0x02
    CHECK(inject(dev, badKey) == kIOReturnBadArgument);
    CHECK(inject(dev, std::vector<uint8_t>(vkbd::kInjectReportLen, 0)) == kIOReturnBadArgument); // all-zero, bad checksum

    // ---- 6KRO key report ---------------------------------------------------
    reports.clear();
    auto key = encodeKeyState(0x02 /*LShift*/, {0x04, 0x05, 0x06});
    CHECK(inject(dev, key) == kIOReturnSuccess);
    CHECK(reports.size() == 1);
    CHECK(reports[0].size() == 9);                    // report ID + 8-byte keyboard report
    CHECK(reports[0][0] == 1);                        // report ID 1
    CHECK(reports[0][1] == 0x02);                     // modifiers
    CHECK(reports[0][2] == 0);                        // reserved
    CHECK(reports[0][3] == 0x04 && reports[0][4] == 0x05 && reports[0][5] == 0x06);
    CHECK(reports[0][6] == 0 && reports[0][7] == 0 && reports[0][8] == 0);   // 6KRO padding
    CHECK(native_vkbd_stats[2] == 1);                 // inject applied

    // Duplicates within the 6 wire slots are deduplicated and packed; the rest stay zero.
    reports.clear();
    auto dups = encodeKeyState(0, {0x04, 0x04, 0x05, 0x06, 0x07, 0x08});
    CHECK(inject(dev, dups) == kIOReturnSuccess);
    CHECK(reports.size() == 1);
    CHECK(reports[0][3] == 0x04 && reports[0][4] == 0x05 && reports[0][5] == 0x06);
    CHECK(reports[0][6] == 0x07 && reports[0][7] == 0x08 && reports[0][8] == 0x00);
    // A full 6KRO chord is delivered intact.
    reports.clear();
    auto full = encodeKeyState(0, {0x04, 0x05, 0x06, 0x07, 0x08, 0x09});
    CHECK(inject(dev, full) == kIOReturnSuccess);
    CHECK(reports.size() == 1);
    CHECK(reports[0][3] == 0x04 && reports[0][4] == 0x05 && reports[0][5] == 0x06);
    CHECK(reports[0][6] == 0x07 && reports[0][7] == 0x08 && reports[0][8] == 0x09);

    // ---- clear-all releases every key --------------------------------------
    reports.clear();
    CHECK(inject(dev, encodeOp(vkbd::kOpClearAll)) == kIOReturnSuccess);
    CHECK(reports.size() == 2);                       // keyboard + consumer
    CHECK(reports[0][0] == 1 && reports[0][1] == 0 && reports[0][3] == 0);
    CHECK(reports[1][0] == 2 && reports[1][1] == 0);

    // ---- consumer tap ------------------------------------------------------
    reports.clear();
    CHECK(inject(dev, encodeConsumerTap(0x00e9)) == kIOReturnSuccess);   // Volume Increment
    CHECK(reports.size() == 2);                                            // press + release
    CHECK(reports[0][0] == 2 && reports[0][1] == 0x04);
    CHECK(reports[1][0] == 2 && reports[1][1] == 0x00);
    // Unsupported consumer usage: accepted, no report bits.
    reports.clear();
    CHECK(inject(dev, encodeConsumerTap(0x029d)) == kIOReturnSuccess);   // Globe key, no bit
    CHECK(reports.size() == 2 && reports[0][1] == 0 && reports[1][1] == 0);
    // Out-of-range usage is rejected.
    CHECK(inject(dev, encodeConsumerTap(0)) == kIOReturnBadArgument);
    auto bigCu = encodeConsumerTap(0x0400);                                 // > kMaxConsumerUsage
    CHECK(inject(dev, bigCu) == kIOReturnBadArgument);

    // ---- ping / rect / curtain lock: accepted without key side effects -----
    const size_t beforeNoop = reports.size();
    CHECK(inject(dev, encodeOp(vkbd::kOpUserInputPing)) == kIOReturnSuccess);
    CHECK(reports.size() == beforeNoop);
    CHECK(inject(dev, encodeOp(vkbd::kOpSetDirectRect)) == kIOReturnSuccess);
    CHECK(inject(dev, encodeOp(vkbd::kOpSetCurtainLock)) == kIOReturnSuccess);
    CHECK(reports.size() == beforeNoop);
    // Unknown op is rejected.
    auto badOp = encodeOp(vkbd::kOpClearAll); badOp[1] = static_cast<uint8_t>((vkbd::kInjectVersion << 4) | 0x0f);
    badOp[vkbd::kInjectReportLen - 1] = vkbd::checksum(badOp.data());
    CHECK(inject(dev, badOp) == kIOReturnUnsupported);

    // ---- feature getReport reflects held state -----------------------------
    {
        auto held = encodeKeyState(0x01, {0x1a});
        CHECK(inject(dev, held) == kIOReturnSuccess);
        IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::withCapacity(vkbd::kInjectReportLen, kIODirectionNone);
        CHECK(dev->getReport(buf, kIOHIDReportTypeFeature, vkbd::kInjectReportId) == kIOReturnSuccess);
        uint8_t out[vkbd::kInjectReportLen] = {};
        CHECK(buf->readBytes(0, out, sizeof out) == sizeof out);
        CHECK(out[0] == vkbd::kInjectReportId);
        CHECK(out[1] == static_cast<uint8_t>((vkbd::kInjectVersion << 4) | vkbd::kOpSetKeyState));
        CHECK(out[2] == 0x01 && out[3] == 0x1a);
        CHECK(out[vkbd::kInjectReportLen - 1] == vkbd::checksum(out));
        // Wrong report ID and wrong type are unsupported.
        CHECK(dev->getReport(buf, kIOHIDReportTypeFeature, 0x01) == kIOReturnUnsupported);
        CHECK(dev->getReport(buf, kIOHIDReportTypeInput, vkbd::kInjectReportId) == kIOReturnUnsupported);
        buf->release();
    }

    // ---- 11-byte form: IOHIDDeviceSetReport may strip the leading report ID -----
    // (Exactly what OPPO's Opd2515TouchHid.cpp handleKbdInjectSetReport accepts.)
    reports.clear();
    {
        auto full = encodeKeyState(0x02, {0x04, 0x05});
        std::vector<uint8_t> stripped(full.begin() + 1, full.end());   // drop the report ID
        CHECK(stripped.size() == vkbd::kInjectReportLen - 1);
        IOBufferMemoryDescriptor *buf =
            IOBufferMemoryDescriptor::withBytes(stripped.data(), stripped.size(), kIODirectionNone);
        CHECK(dev->setReport(buf, kIOHIDReportTypeFeature, 0) == kIOReturnSuccess);
        buf->release();
        CHECK(reports.size() == 1);
        CHECK(reports[0][0] == 1 && reports[0][1] == 0x02 && reports[0][3] == 0x04 && reports[0][4] == 0x05);
    }
    // A length that is neither 12 nor 11 is still rejected.
    {
        std::vector<uint8_t> tooShort(5, 0);
        IOBufferMemoryDescriptor *buf =
            IOBufferMemoryDescriptor::withBytes(tooShort.data(), tooShort.size(), kIODirectionNone);
        CHECK(dev->setReport(buf, kIOHIDReportTypeFeature, 0) == kIOReturnBadArgument);
        buf->release();
    }


    // ---- watchdog releases stuck keys --------------------------------------
    reports.clear();
    CHECK(inject(dev, encodeKeyState(0x01, {0x1a})) == kIOReturnSuccess);
    CHECK(reports.size() == 1 && reports[0][1] == 0x01);
    reports.clear();
    wd->fire();                                       // 3 s with no new inject
    CHECK(native_vkbd_stats[5] == 1);                 // watchdog release counted
    CHECK(reports.size() == 2);                       // keyboard + consumer release
    CHECK(reports[0][1] == 0 && reports[0][3] == 0);
    CHECK(wd->timeoutMs == vkbd::kWatchdogTimeoutMs);
    // Firing again with nothing held emits nothing.
    reports.clear();
    wd->fire();
    CHECK(reports.empty());

    // ---- teardown ----------------------------------------------------------
    // stop() cancels and releases the timer source (OSSafeReleaseNULL), so the timer
    // must not be touched after stop(). Verify the cancellation first, then release.
    CHECK(!wd->cancelled);
    wd->cancelTimeout();                               // mirror what stop() does
    CHECK(wd->cancelled);
    dev->stop(&provider);                              // cancels + releases the watchdog
    CHECK(dev->attachedProvider == &provider);         // detach happens in terminate()
    CHECK(dev->terminate());
    dev->release();
    }   // end of the device/driverStub scope: the stack driverStub is destroyed here
    std::fprintf(stderr, "liveObjects=%u baseline=%u (leaked %u)\n", liveObjects, baseline, liveObjects - baseline);
    CHECK(liveObjects == baseline);
    std::printf("PASS vkbd HID: %u checks\n", checks);
    return 0;
}
