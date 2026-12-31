// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host stand-in: IOHIDDevice derives from the HID mock's IOService/OSObject chain and
// mixes in the registry surface (children, event-driver flag) the kernel's
// IORegistryEntry provides.
#define MOCKHID_NO_IOHIDDEVICE
#include "../../MockVkbd.h"

class IOHIDDevice : public IOService {
public:
    // Registry surface (kernel: IORegistryEntry base class).
    IORegistryEntry registry;
    std::vector<IORegistryEntry *> &children = registry.children;

    virtual IOWorkLoop *getWorkLoop() const {return nullptr;}
    virtual OSString *newTransportString() const {return nullptr;}
    virtual OSString *newProductString() const {return nullptr;}
    virtual OSNumber *newVendorIDNumber() const {return nullptr;}
    virtual OSNumber *newProductIDNumber() const {return nullptr;}
    virtual IOReturn newReportDescriptor(IOMemoryDescriptor **) const {return kIOReturnUnsupported;}
    virtual IOReturn getReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits) {return kIOReturnUnsupported;}
    virtual IOReturn setReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits) {return kIOReturnUnsupported;}
    bool start(IOService *) override {
        const int idx = superStartCallIndex++;
        return !(failSuperStart || idx == failSuperStartAt);
    }
    void stop(IOService *) override {}
    std::map<std::string, bool> boolProperties;
    bool setProperty(const char *key, bool value) {boolProperties[key] = value; return true;}
    std::map<std::string, uint64_t> numberProperties;
    bool setProperty(const char *key, unsigned long long value, unsigned bits) {(void)bits; numberProperties[key] = value; return true;}
    bool setProperty(const char *key, const char *value) {boolProperties[key] = (value != nullptr); return true;}
    std::map<std::string, std::vector<uint8_t>> dataProperties;
    bool setProperty(const char *key, const void *bytes, unsigned length) {
        dataProperties[key].assign(static_cast<const uint8_t *>(bytes), static_cast<const uint8_t *>(bytes) + length); return true;
    }
    int handleReport(IOMemoryDescriptor *report, IOHIDReportType, IOOptionBits) {
        const std::vector<uint8_t> before(report->data.begin(), report->data.begin() + report->length);
        if (reportCallback) reportCallback();
        if (before != std::vector<uint8_t>(report->data.begin(), report->data.begin() + report->length)) return kIOReturnBadArgument;
        // Record the bytes and the sender only: the caller owns the descriptor and
        // releases it immediately after handleReport returns (as the kernel does).
        reports.push_back(before); reportSenders.push_back(this); return kIOReturnSuccess;
    }
    // The kernel's IOHIDDevice::metaCast("IOHIDDevice") succeeds; the registry lookup
    // is forwarded to the mixed-in registry surface.
    virtual bool metaCast(const char *name) {
        return std::strcmp(name, "IOHIDDevice") == 0 || registry.metaCast(name);
    }
    OSIterator *getChildIterator(const char *plane) { return registry.getChildIterator(plane); }
};
