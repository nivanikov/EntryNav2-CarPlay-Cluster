// Link-time stand-ins for the head unit's libAppFramework.A.so / libCoreFramework.A.so: only the names the plugin
// imports, so the plugin is linked with -z defs and gets both as NEEDED. Never installed: on the car the HMI's own
// libraries resolve these names (install.sh checks that with the head unit's loader before copying anything).
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "../src/bmw_framework.hpp"
namespace bmw {
#ifdef STUB_CORE
template <typename T> BasicString<T>::BasicString(const T*) : m_data(0) {}
template <typename T> BasicString<T>::BasicString(const BasicString&) : m_data(0) {}
template <typename T> BasicString<T>::~BasicString() {}
template class BasicString<char>;
template class BasicString<unsigned short>;
TextID::TextID(unsigned id) : m_id(id), m_type(0) {}
#else
bool Parcel::readBool(bool&) const { return false; }
PluginApp::PluginApp(IDispatcher&, BasicString<char>, unsigned, unsigned, RHMIInterfaceVersion, const Bundle&,
                     const Bundle&) {}
void PluginApp::post(Runnable*, unsigned) {}
void PluginApp::updateModel(unsigned, bool) {}
void PluginApp::updateModel(unsigned, const TextID&) {}
void PluginApp::updateModel(unsigned, const BasicString<unsigned short>&) {}
void PluginApp::addHandler(unsigned, const ActionDelegate&) {}
void PluginApp::addHandler(unsigned, unsigned, const ActionDelegate&) {}
bool PluginApp::onInit() { return true; }
void PluginApp::onFinalize() {}
#endif
}
