#include "brokersessionstore.h"
#include "brokerkeychain_mac.h"

#include <QDebug>

// macOS implementation: one generic-password item per broker in the user's
// login keychain. Service PLANK_BROKER_KEYCHAIN_SERVICE, account = the
// normalized broker address (host:port), data = the same JSON record as the
// Windows store (address and pin-set id inside, so a changed address or pin
// list is detected), this device only, not synchronized. Never prompts: an
// item this build may not read (an earlier ad-hoc signed build made it) or a
// corrupt one is deleted and treated as absent. See brokersessionstore.h.

namespace BrokerSessionStore {

using namespace BrokerKeychain;

namespace {

const int MaxDeletes = 16;

// kSecClassGenericPassword, our service, and the account when given. Search
// and delete queries also forbid UI (an add takes no kSecUse* key; the
// KeychainNoUi scope covers it).
CFMutableDictionaryRef createQuery(const QString& account, bool search = true)
{
    CFMutableDictionaryRef query = createDictionary();
    CfRef<CFStringRef> serviceName(createString(service()));
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query, kSecAttrService, serviceName.get());
    if (!account.isEmpty()) {
        CfRef<CFStringRef> accountName(createString(account));
        CFDictionarySetValue(query, kSecAttrAccount, accountName.get());
    }
    if (search) forbidUi(query);
    return query;
}

// Deletes every item matching (repeated: SecItemDelete may remove only one).
OSStatus deleteMatching(const QString& account)
{
    CfRef<CFMutableDictionaryRef> query(createQuery(account));
    OSStatus status = errSecSuccess;
    for (int i = 0; i < MaxDeletes; ++i) {
        status = SecItemDelete(query.get());
        if (status != errSecSuccess) break;
    }
    return status == errSecItemNotFound ? errSecSuccess : status;
}

void removeItems(const QString& account, const char* why)
{
    const OSStatus status = deleteMatching(account);
    if (status != errSecSuccess) {
        qWarning() << "Remote access: could not delete the stored session (" << why << "), keychain status" << status;
    }
}

}

bool isAvailable() { return true; }

bool save(const QString& address, const QStringList& pins, const Saved& saved)
{
    const QString account = normalizedAddress(address);
    if (account.isEmpty() || saved.username.isEmpty() || saved.token.isEmpty()) return false;
    QByteArray plain = encode(address, pinsId(pins), saved);
    if (plain.size() > MaxPlainSize) {
        plain.fill('\0');
        return false;
    }
    CfRef<CFDataRef> data(createData(plain));
    plain.fill('\0');
    if (!data) return false;

    KeychainNoUi noUi;
    // Replace any previous session for this broker (also one an earlier build
    // made: deleting needs no access to its secret).
    const OSStatus deleted = deleteMatching(account);
    if (deleted != errSecSuccess) {
        qWarning() << "Remote access: could not replace the stored session, keychain status" << deleted;
        return false;
    }
    CfRef<CFMutableDictionaryRef> add(createQuery(account, false));
    CfRef<CFStringRef> label(createString(QStringLiteral("%1 session").arg(service())));
    CFDictionarySetValue(add.get(), kSecValueData, data.get());
    CFDictionarySetValue(add.get(), kSecAttrLabel, label.get());
    CFDictionarySetValue(add.get(), kSecAttrAccessible, kSecAttrAccessibleWhenUnlockedThisDeviceOnly);
    CFDictionarySetValue(add.get(), kSecAttrSynchronizable, kCFBooleanFalse);
    const OSStatus status = SecItemAdd(add.get(), nullptr);
    if (status != errSecSuccess) {
        qWarning() << "Remote access: could not store the session in the keychain, status" << status;
        return false;
    }
    qInfo() << "Remote access: session stored in the login keychain";
    return true;
}

bool load(const QString& address, const QStringList& pins, Saved& saved)
{
    saved = Saved();
    const QString account = normalizedAddress(address);
    if (account.isEmpty()) return false;

    KeychainNoUi noUi;
    CfRef<CFMutableDictionaryRef> query(createQuery(account));
    CFDictionarySetValue(query.get(), kSecReturnData, kCFBooleanTrue);
    CFDictionarySetValue(query.get(), kSecMatchLimit, kSecMatchLimitOne);
    CfRef<CFTypeRef> result;
    const OSStatus status = SecItemCopyMatching(query.get(), result.out());
    if (status == errSecItemNotFound) return false;
    if (status != errSecSuccess) {
        if (accessDenied(status)) {
            // Made by an earlier build (or the keychain is locked): unusable
            // without a prompt, so it is dropped and a sign-in follows.
            qInfo() << "Remote access: the stored session is not readable by this build (keychain status"
                    << status << "); removing it";
            removeItems(account, "unreadable");
        } else {
            qWarning() << "Remote access: could not read the stored session, keychain status" << status;
        }
        return false;
    }
    if (!result || CFGetTypeID(result.get()) != CFDataGetTypeID() ||
            CFDataGetLength(static_cast<CFDataRef>(result.get())) <= 0 ||
            CFDataGetLength(static_cast<CFDataRef>(result.get())) > MaxStoredSize) {
        removeItems(account, "corrupt");
        return false;
    }
    QByteArray plain = toByteArray(static_cast<CFDataRef>(result.get()));
    result.reset();
    const bool ok = decode(plain, address, pinsId(pins), saved);
    plain.fill('\0');
    if (!ok) {
        saved = Saved();
        removeItems(account, "corrupt or for other pins");
    }
    return ok;
}

void clear(const QString& address)
{
    const QString account = normalizedAddress(address);
    if (account.isEmpty()) return;
    KeychainNoUi noUi;
    removeItems(account, "cleared");
}

void clearAllExcept(const QString& keepAddress)
{
    const QString keep = normalizedAddress(keepAddress);
    KeychainNoUi noUi;
    if (keep.isEmpty()) {
        removeItems(QString(), "cleared");
        return;
    }
    // Attributes only (no secret is read, so no access check is involved).
    CfRef<CFMutableDictionaryRef> query(createQuery(QString()));
    CFDictionarySetValue(query.get(), kSecReturnAttributes, kCFBooleanTrue);
    CFDictionarySetValue(query.get(), kSecMatchLimit, kSecMatchLimitAll);
    CfRef<CFTypeRef> result;
    const OSStatus status = SecItemCopyMatching(query.get(), result.out());
    if (status == errSecItemNotFound) return;
    if (status != errSecSuccess || !result || CFGetTypeID(result.get()) != CFArrayGetTypeID()) {
        qWarning() << "Remote access: could not list stored sessions, keychain status" << status;
        return;
    }
    const auto items = static_cast<CFArrayRef>(result.get());
    QStringList others;
    for (CFIndex i = 0; i < CFArrayGetCount(items); ++i) {
        const auto item = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(items, i));
        if (item == nullptr || CFGetTypeID(item) != CFDictionaryGetTypeID()) continue;
        const QString account = toText(CFDictionaryGetValue(item, kSecAttrAccount));
        // An empty account would widen the delete to every item: skip it.
        if (!account.isEmpty() && account != keep && !others.contains(account)) others.append(account);
    }
    for (const QString& account : others) removeItems(account, "other broker");
}

}
