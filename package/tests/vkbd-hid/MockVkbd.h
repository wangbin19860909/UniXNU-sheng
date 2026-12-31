// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal synchronous IOKit stand-ins so ShengVkbdDevice.cpp compiles and runs on the host.
// Extends package/tests/keyboard-hid/MockHid.h with the timer/registry/iterator types the
// virtual keyboard uses (KeyboardCover does not need them).
#pragma once
#include "MockHid.h"
#include <vector>

// ---- IORegistryEntry / OSIterator / service plane ---------------------------
inline const char *gIOServicePlane = "IOService";

// The kernel's IORegistryEntry is the base of IOService and an OSObject. On the host
// IOHIDDevice already derives from IOService/OSObject, so the registry surface is held
// by value as a member (single inheritance, no diamond).
class IORegistryEntry : public OSObject {
public:
    std::vector<IORegistryEntry *> children;
    bool isEventDriver = false;
    ~IORegistryEntry() override = default;
    virtual bool metaCast(const char *name) {
        return isEventDriver && std::strcmp(name, "IOHIDEventDriver") == 0;
    }
    virtual class OSIterator *getChildIterator(const char *);
};

class OSIterator : public OSObject {
    std::vector<IORegistryEntry *> items;
    size_t index = 0;
public:
    explicit OSIterator(std::vector<IORegistryEntry *> v) : items(std::move(v)) {}
    OSObject *getNextObject() { return index < items.size() ? items[index++] : nullptr; }
};

inline OSIterator *IORegistryEntry::getChildIterator(const char *) { return new OSIterator(children); }

// ---- IOTimerEventSource ------------------------------------------------------
class IOTimerEventSource : public OSObject {
public:
    using Action = void (*)(OSObject *, IOTimerEventSource *);
    Action action = nullptr;
    OSObject *owner = nullptr;
    unsigned timeoutMs = 0;
    bool cancelled = false;
    static IOTimerEventSource *timerEventSource(OSObject *o, Action a) {
        auto *t = new IOTimerEventSource; t->owner = o; t->action = a; return t;
    }
    void setTimeoutMS(unsigned ms) { timeoutMs = ms; cancelled = false; }
    void cancelTimeout() { cancelled = true; }
    void fire() { if (action) action(owner, this); }
};

// ---- PE_parse_boot_argn ------------------------------------------------------
inline bool hostBootArgsVkbd = true;
inline bool PE_parse_boot_argn(const char *key, void *out, unsigned size) {
    if (std::strcmp(key, "vkbd") == 0 && size == sizeof(unsigned)) {
        *static_cast<unsigned *>(out) = hostBootArgsVkbd ? 1 : 0;
        return true;
    }
    return false;
}
