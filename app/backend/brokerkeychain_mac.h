#pragma once

// Shared helpers for the macOS broker device key (brokerdevicekey_mac.mm) and
// session store (brokersessionstore_mac.mm). macOS only; include from .mm.
//
// Builds are ad-hoc signed (no Developer ID), so everything lives in the
// user's login (file-based) keychain: no Secure Enclave, no data-protection
// keychain, no keychain-access-groups. An ad-hoc re-signed app (an update) is
// a different app to the keychain's access lists, so reading a secret or
// signing with a key made by an earlier build would normally show a keychain
// prompt. PLANK never shows one: every keychain call runs inside a
// KeychainNoUi scope and queries also carry kSecUseAuthenticationUIFail, so
// such a call fails (errSecInteractionNotAllowed / errSecAuthFailed) and the
// caller treats the item as absent.

#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>

#include <QByteArray>
#include <QString>

#include <mutex>

// Keychain service of the stored session (generic password) and prefix of the
// device key's application tag. Override at build time with
// DEFINES += PLANK_BROKER_KEYCHAIN_SERVICE=\\\"My.Service\\\" (a C string).
#ifndef PLANK_BROKER_KEYCHAIN_SERVICE
#define PLANK_BROKER_KEYCHAIN_SERVICE "PLANK.Client.broker"
#endif

namespace BrokerKeychain {

inline QString service() { return QString::fromUtf8(PLANK_BROKER_KEYCHAIN_SERVICE); }

// Owns one CoreFoundation reference (released once).
template <typename T>
class CfRef
{
public:
    CfRef() = default;
    explicit CfRef(T ref) : m_Ref(ref) {}
    CfRef(const CfRef&) = delete;
    CfRef& operator=(const CfRef&) = delete;
    ~CfRef() { reset(); }
    T get() const { return m_Ref; }
    explicit operator bool() const { return m_Ref != nullptr; }
    void reset(T ref = nullptr)
    {
        if (m_Ref != nullptr) CFRelease(m_Ref);
        m_Ref = ref;
    }
    // For Copy/Create out-parameters (T*). Releases what was held.
    T* out()
    {
        reset();
        return &m_Ref;
    }

private:
    T m_Ref = nullptr;
};

inline CFStringRef createString(const QString& value)
{
    const QByteArray utf8 = value.toUtf8();
    return CFStringCreateWithBytes(kCFAllocatorDefault, reinterpret_cast<const UInt8*>(utf8.constData()),
                                   CFIndex(utf8.size()), kCFStringEncodingUTF8, false);
}

inline CFDataRef createData(const QByteArray& value)
{
    return CFDataCreate(kCFAllocatorDefault, reinterpret_cast<const UInt8*>(value.constData()), CFIndex(value.size()));
}

inline QByteArray toByteArray(CFDataRef data)
{
    if (data == nullptr) return {};
    return QByteArray(reinterpret_cast<const char*>(CFDataGetBytePtr(data)), int(CFDataGetLength(data)));
}

// A CFString or CFData attribute value as text; empty for anything else.
inline QString toText(CFTypeRef value)
{
    if (value == nullptr) return {};
    if (CFGetTypeID(value) == CFDataGetTypeID()) return QString::fromUtf8(toByteArray(static_cast<CFDataRef>(value)));
    if (CFGetTypeID(value) != CFStringGetTypeID()) return {};
    const auto string = static_cast<CFStringRef>(value);
    const CFIndex length = CFStringGetLength(string);
    const CFIndex size = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
    QByteArray buffer(int(size), '\0');
    if (!CFStringGetCString(string, buffer.data(), size, kCFStringEncodingUTF8)) return {};
    return QString::fromUtf8(buffer.constData());
}

inline CFMutableDictionaryRef createDictionary()
{
    return CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                     &kCFTypeDictionaryValueCallBacks);
}

// Asks Security never to show UI for this query (fails instead).
inline void forbidUi(CFMutableDictionaryRef query)
{
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    CFDictionarySetValue(query, kSecUseAuthenticationUI, kSecUseAuthenticationUIFail);
#pragma clang diagnostic pop
}

// The item exists but this build may not use it (keychain access list of an
// earlier ad-hoc signed build, or the keychain is locked and would need a
// prompt): treated as no item.
inline bool accessDenied(OSStatus status)
{
    return status == errSecInteractionNotAllowed || status == errSecAuthFailed ||
            status == errSecNoAccessForItem || status == errSecUserCanceled;
}

inline OSStatus errorCode(CFErrorRef error)
{
    return error == nullptr ? errSecInternalComponent : OSStatus(CFErrorGetCode(error));
}

// Serializes PLANK's keychain calls and turns keychain user interaction off
// for their duration (process wide, restored afterwards). Nested scopes on
// one thread are fine. SecKeychainSetUserInteractionAllowed is deprecated but
// is the switch that also covers SecKeyCreateSignature, which takes no query
// to put kSecUseAuthenticationUIFail on.
class KeychainNoUi
{
public:
    KeychainNoUi() : m_Lock(mutex())
    {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        Boolean allowed = false;
        m_Restore = SecKeychainGetUserInteractionAllowed(&allowed) == errSecSuccess && allowed;
        SecKeychainSetUserInteractionAllowed(false);
#pragma clang diagnostic pop
    }
    ~KeychainNoUi()
    {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        if (m_Restore) SecKeychainSetUserInteractionAllowed(true);
#pragma clang diagnostic pop
    }
    KeychainNoUi(const KeychainNoUi&) = delete;
    KeychainNoUi& operator=(const KeychainNoUi&) = delete;

private:
    static std::recursive_mutex& mutex()
    {
        static std::recursive_mutex instance;
        return instance;
    }
    std::lock_guard<std::recursive_mutex> m_Lock;
    bool m_Restore = false;
};

}
