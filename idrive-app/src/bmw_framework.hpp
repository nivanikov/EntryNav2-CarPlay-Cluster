// Minimal EntryNav2 RHMI PluginApp framework declarations (C++98).
//
// Required Notice: Copyright (c) 2026 cerary (https://github.com/cerary/mini-entrynav2-carplay-hud)
// Taken from mini-entrynav2-carplay-hud plugin-app/src/bmw_framework.hpp (PolyForm Noncommercial 1.0.0), verified
// there against EntryNav2 libAppFramework.A.so / libCoreFramework.A.so; the vtable slots and the 0x200 storage match
// MGD4096's Gauge App notes (docs/EntryNav2/PluginApp.md, car-verified on an F40).
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef CPC_BMW_FRAMEWORK_HPP
#define CPC_BMW_FRAMEWORK_HPP

#include <stddef.h>

namespace bmw {
class IDispatcher;
class Bundle;
class Runnable;

class Parcel {
public:
    bool readBool(bool& out) const;          // _ZNK3bmw6Parcel8readBoolERb
};

enum RHMIInterfaceVersion { RHMI_INTERFACE_VERSION_1 = 1 };

template <typename T> class BasicString {
public:
    BasicString(const T* s);                 // _ZN3bmw11BasicStringIcEC1EPKc
    BasicString(const BasicString& other);
    ~BasicString();
    const T* raw() const { return m_data; }
private:
    T* m_data;
};

class TextID {
public:
    explicit TextID(unsigned id);            // _ZN3bmw6TextIDC1Ej
private:
    unsigned m_id, m_type;
};

template <typename R, typename A1, typename A2, typename A3, typename A4> struct Delegate {
    void* object;
    R (*stub)(void* object, A1 a1);
};
typedef Delegate<bool, const Parcel&, void, void, void> ActionDelegate;

const size_t kPluginAppStorage = 0x200;

class PluginApp {
public:
    PluginApp(IDispatcher& dispatcher, BasicString<char> name, unsigned major, unsigned minor,
              RHMIInterfaceVersion rhmi, const Bundle& params, const Bundle& config);
    void post(Runnable* runnable, unsigned delayMs);
    void updateModel(unsigned modelId, bool value);
    void updateModel(unsigned modelId, const TextID& text);
    void updateModel(unsigned modelId, const BasicString<unsigned short>& text);
    void addHandler(unsigned actionId, const ActionDelegate& handler);
    void addHandler(unsigned stateId, unsigned eventId, const ActionDelegate& handler);
    bool onInit();
    void onFinalize();
private:
    unsigned char m_storage[kPluginAppStorage];
};
} // namespace bmw

namespace cpc {
enum { kSlotOnError = 21, kSlotOnInit = 22, kSlotOnFinalize = 23, kVtblSlots = 34 };
} // namespace cpc

#endif
