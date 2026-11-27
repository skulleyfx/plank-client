#include "brokerdevicekey.h"
#include "brokerkeychain_mac.h"

#include <QDebug>
#include <QVector>

// macOS implementation: a permanent ECDSA P-256 key pair in the user's login
// (file-based) keychain, made with SecKeyCreateRandomKey, private part
// non-extractable and signing only. Application tag
// "<service>.<authority>.g<N>" (service = PLANK_BROKER_KEYCHAIN_SERVICE),
// label "<service> device key <authority>" (used to list all generations).
//
// The newest generation is the key. It is replaced (deleted where possible,
// then made again under N+1) when it is unusable: it has the wrong
// properties, the generation is ambiguous (two keys, e.g. two first sign-ins
// at once), or this build may not sign with it -- an ad-hoc re-signed update
// is a different app to the keychain's access list and signing would need a
// prompt, which PLANK never shows (see brokerkeychain_mac.h). Replacing the
// key means the broker refuses the old bound session and the user signs in
// again. Only publicKey() (sign-in) creates or replaces; sign() never does.

namespace BrokerDeviceKey {

using namespace BrokerKeychain;
using Signature = PlankBrokerClient::DeviceSignature;

namespace {

constexpr int MaxGeneration = 999;
constexpr int MaxDeletes = 16;

QString normalized(const QString& authority) { return authority.trimmed().toLower(); }

QString tagPrefix(const QString& authority)
{
    return service() + QLatin1Char('.') + normalized(authority) + QStringLiteral(".g");
}

QString labelFor(const QString& authority)
{
    return QStringLiteral("%1 device key %2").arg(service(), normalized(authority));
}

// Generation from an application tag of this authority, else 0.
int generationOf(const QString& tag, const QString& prefix)
{
    if (!tag.startsWith(prefix)) return 0;
    const QString digits = tag.mid(prefix.size());
    if (digits.isEmpty() || digits.size() > 3 || digits.startsWith(QLatin1Char('0'))) return 0;
    for (const QChar c : digits) {
        if (!c.isDigit() || c.unicode() > '9') return 0;
    }
    const int generation = digits.toInt();
    return generation >= 1 && generation <= MaxGeneration ? generation : 0;
}

struct Found {
    int generation = 0;
    SecKeyRef key = nullptr; // not owned; lives in Listing::result
};

struct Listing {
    OSStatus status = errSecSuccess; // errSecSuccess also when there is no key
    CfRef<CFTypeRef> result;
    QVector<Found> keys; // private keys of this authority, any generation
    int newest = 0;      // highest generation seen
    int newestCount = 0; // keys with that generation
    const Found* current() const
    {
        for (const Found& found : keys) {
            if (found.generation == newest) return &found;
        }
        return nullptr;
    }
};

// Lists this authority's private keys (attributes and references; no private
// key operation, so no access check). Caller holds a KeychainNoUi scope.
void listKeys(const QString& authority, Listing& listing)
{
    CfRef<CFMutableDictionaryRef> query(createDictionary());
    CfRef<CFStringRef> label(createString(labelFor(authority)));
    CFDictionarySetValue(query.get(), kSecClass, kSecClassKey);
    CFDictionarySetValue(query.get(), kSecAttrKeyType, kSecAttrKeyTypeECSECPrimeRandom);
    CFDictionarySetValue(query.get(), kSecAttrKeyClass, kSecAttrKeyClassPrivate);
    CFDictionarySetValue(query.get(), kSecAttrLabel, label.get());
    CFDictionarySetValue(query.get(), kSecReturnRef, kCFBooleanTrue);
    CFDictionarySetValue(query.get(), kSecReturnAttributes, kCFBooleanTrue);
    CFDictionarySetValue(query.get(), kSecMatchLimit, kSecMatchLimitAll);
    forbidUi(query.get());
    listing.status = SecItemCopyMatching(query.get(), listing.result.out());
    if (listing.status == errSecItemNotFound) {
        listing.status = errSecSuccess;
        return;
    }
    if (listing.status != errSecSuccess) return;
    if (!listing.result || CFGetTypeID(listing.result.get()) != CFArrayGetTypeID()) {
        listing.status = errSecInternalComponent;
        return;
    }
    const QString prefix = tagPrefix(authority);
    const auto items = static_cast<CFArrayRef>(listing.result.get());
    for (CFIndex i = 0; i < CFArrayGetCount(items); ++i) {
        const auto item = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(items, i));
        if (item == nullptr || CFGetTypeID(item) != CFDictionaryGetTypeID()) continue;
        const auto ref = CFDictionaryGetValue(item, kSecValueRef);
        if (ref == nullptr || CFGetTypeID(ref) != SecKeyGetTypeID()) continue;
        const int generation = generationOf(toText(CFDictionaryGetValue(item, kSecAttrApplicationTag)), prefix);
        if (generation == 0) continue;
        Found found;
        found.generation = generation;
        found.key = static_cast<SecKeyRef>(const_cast<void*>(ref));
        listing.keys.append(found);
        if (generation > listing.newest) {
            listing.newest = generation;
            listing.newestCount = 0;
        }
        if (generation == listing.newest) ++listing.newestCount;
    }
}

// A boolean attribute (CFBoolean, or a CFNumber from the file keychain).
bool flag(CFDictionaryRef attributes, CFStringRef key, bool& value)
{
    const CFTypeRef v = attributes == nullptr ? nullptr : CFDictionaryGetValue(attributes, key);
    if (v == nullptr) return false;
    if (CFGetTypeID(v) == CFBooleanGetTypeID()) {
        value = CFBooleanGetValue(static_cast<CFBooleanRef>(v));
        return true;
    }
    int number = 0;
    if (CFGetTypeID(v) != CFNumberGetTypeID() ||
            !CFNumberGetValue(static_cast<CFNumberRef>(v), kCFNumberIntType, &number)) return false;
    value = number != 0;
    return true;
}

// P-256, not extractable, may sign (ECDSA SHA-256). Unreported properties
// are tolerated (the file keychain does not report every one); reported wrong
// ones are not. Reads attributes only: no access check.
bool propertiesOk(SecKeyRef key)
{
    if (!SecKeyIsAlgorithmSupported(key, kSecKeyOperationTypeSign, kSecKeyAlgorithmECDSASignatureMessageX962SHA256))
        return false;
    CfRef<CFDictionaryRef> attributes(SecKeyCopyAttributes(key));
    if (!attributes) return false;
    // The listing already asked for EC keys; the file keychain may report the
    // type as kSecAttrKeyTypeEC (the same CSSM algorithm).
    const CFTypeRef type = CFDictionaryGetValue(attributes.get(), kSecAttrKeyType);
    if (type != nullptr) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        const CFStringRef ec = kSecAttrKeyTypeEC;
#pragma clang diagnostic pop
        if (CFGetTypeID(type) != CFStringGetTypeID() ||
                (CFStringCompare(static_cast<CFStringRef>(type), kSecAttrKeyTypeECSECPrimeRandom, 0) != kCFCompareEqualTo &&
                 CFStringCompare(static_cast<CFStringRef>(type), ec, 0) != kCFCompareEqualTo))
            return false;
    }
    const CFTypeRef bits = CFDictionaryGetValue(attributes.get(), kSecAttrKeySizeInBits);
    int size = 0;
    if (bits != nullptr && (CFGetTypeID(bits) != CFNumberGetTypeID() ||
            !CFNumberGetValue(static_cast<CFNumberRef>(bits), kCFNumberIntType, &size) || size != 256))
        return false;
    bool value = false;
    // Seen in testing (macOS 27, login keychain): a key made with
    // kSecAttrIsExtractable false is reported back as extractable = 1, so a
    // reported extractable flag alone cannot reject the key (it rejected every
    // key and every sign-in was unbound). It fails only when the keychain also
    // reports the key as not sensitive (exportable in the clear).
    if (flag(attributes.get(), kSecAttrIsExtractable, value) && value) {
        bool sensitive = true;
        if (!flag(attributes.get(), kSecAttrIsSensitive, sensitive)) {
            static bool logged = false;
            if (!logged) {
                logged = true;
                qInfo() << "Remote access: keychain reports the device key as extractable, sensitivity not reported";
            }
        } else if (!sensitive) {
            qWarning() << "Remote access: device key is extractable and not sensitive";
            return false;
        }
    }
    if (flag(attributes.get(), kSecAttrCanSign, value) && !value) {
        qWarning() << "Remote access: device key cannot sign";
        return false;
    }
    return true;
}

// Uncompressed public point as SPKI DER, else {}.
QByteArray publicSpki(SecKeyRef key)
{
    CfRef<SecKeyRef> publicKey(SecKeyCopyPublicKey(key));
    if (!publicKey) return {};
    CfRef<CFErrorRef> error;
    CfRef<CFDataRef> point(SecKeyCopyExternalRepresentation(publicKey.get(), error.out()));
    if (!point) return {};
    return PlankBroker::p256Spki(toByteArray(point.get()));
}

// ECDSA P-256 SHA-256 over message, ASN.1 DER, verified with the public key.
// status: errSecSuccess, or why it failed (accessDenied() = not usable by
// this build without a prompt).
QByteArray signDer(SecKeyRef key, const QByteArray& message, OSStatus& status)
{
    const SecKeyAlgorithm algorithm = kSecKeyAlgorithmECDSASignatureMessageX962SHA256;
    status = errSecInternalComponent;
    CfRef<CFDataRef> data(createData(message));
    if (!data) return {};
    CfRef<CFErrorRef> error;
    CfRef<CFDataRef> signature(SecKeyCreateSignature(key, algorithm, data.get(), error.out()));
    if (!signature) {
        status = errorCode(error.get());
        return {};
    }
    CfRef<SecKeyRef> publicKey(SecKeyCopyPublicKey(key));
    CfRef<CFErrorRef> verifyError;
    if (!publicKey ||
            !SecKeyVerifySignature(publicKey.get(), algorithm, data.get(), signature.get(), verifyError.out())) {
        status = errSecInternalComponent;
        return {};
    }
    const QByteArray der = toByteArray(signature.get());
    // SEQUENCE of two INTEGERs of at most 33 bytes each.
    if (der.size() < 8 || der.size() > 72 || der.front() != '\x30') return {};
    status = errSecSuccess;
    return der;
}

// Deletes the public and private key of one generation (repeated:
// SecItemDelete may remove only one match). Needs no access to the key.
OSStatus deleteGeneration(const QString& authority, int generation)
{
    CfRef<CFMutableDictionaryRef> query(createDictionary());
    CfRef<CFDataRef> tag(createData(DeviceKey::keyName(authority, generation).toUtf8()));
    CFDictionarySetValue(query.get(), kSecClass, kSecClassKey);
    CFDictionarySetValue(query.get(), kSecAttrKeyType, kSecAttrKeyTypeECSECPrimeRandom);
    CFDictionarySetValue(query.get(), kSecAttrApplicationTag, tag.get());
    forbidUi(query.get());
    OSStatus status = errSecSuccess;
    for (int i = 0; i < MaxDeletes; ++i) {
        status = SecItemDelete(query.get());
        if (status != errSecSuccess) break;
    }
    return status == errSecItemNotFound ? errSecSuccess : status;
}

void deleteAll(const QString& authority, const Listing& listing, const char* why)
{
    QVector<int> generations;
    for (const Found& found : listing.keys) {
        if (!generations.contains(found.generation)) generations.append(found.generation);
    }
    for (int generation : generations) {
        const OSStatus status = deleteGeneration(authority, generation);
        if (status == errSecSuccess) {
            qInfo() << "Remote access: removed device key generation" << generation << "(" << why << ")";
        } else {
            qWarning() << "Remote access: could not remove device key generation" << generation
                       << "(" << why << "), keychain status" << status;
        }
    }
}

// Makes generation N; on success key holds a new reference.
OSStatus createKey(const QString& authority, int generation, CfRef<SecKeyRef>& key)
{
    CfRef<CFDataRef> tag(createData(DeviceKey::keyName(authority, generation).toUtf8()));
    CfRef<CFStringRef> label(createString(labelFor(authority)));
    int bits = 256;
    CfRef<CFNumberRef> size(CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &bits));
    CfRef<CFMutableDictionaryRef> privateAttributes(createDictionary());
    CFDictionarySetValue(privateAttributes.get(), kSecAttrIsPermanent, kCFBooleanTrue);
    CFDictionarySetValue(privateAttributes.get(), kSecAttrApplicationTag, tag.get());
    CFDictionarySetValue(privateAttributes.get(), kSecAttrLabel, label.get());
    CFDictionarySetValue(privateAttributes.get(), kSecAttrIsExtractable, kCFBooleanFalse);
    CFDictionarySetValue(privateAttributes.get(), kSecAttrCanSign, kCFBooleanTrue);
    CFDictionarySetValue(privateAttributes.get(), kSecAttrCanDecrypt, kCFBooleanFalse);
    CFDictionarySetValue(privateAttributes.get(), kSecAttrCanDerive, kCFBooleanFalse);
    CfRef<CFMutableDictionaryRef> publicAttributes(createDictionary());
    CFDictionarySetValue(publicAttributes.get(), kSecAttrIsPermanent, kCFBooleanTrue);
    CFDictionarySetValue(publicAttributes.get(), kSecAttrApplicationTag, tag.get());
    CFDictionarySetValue(publicAttributes.get(), kSecAttrLabel, label.get());
    CfRef<CFMutableDictionaryRef> parameters(createDictionary());
    CFDictionarySetValue(parameters.get(), kSecAttrKeyType, kSecAttrKeyTypeECSECPrimeRandom);
    CFDictionarySetValue(parameters.get(), kSecAttrKeySizeInBits, size.get());
    CFDictionarySetValue(parameters.get(), kSecAttrIsPermanent, kCFBooleanTrue);
    CFDictionarySetValue(parameters.get(), kSecPrivateKeyAttrs, privateAttributes.get());
    CFDictionarySetValue(parameters.get(), kSecPublicKeyAttrs, publicAttributes.get());
    // No kSecUseDataProtectionKeychain / kSecAttrTokenID: the login keychain
    // (ad-hoc signed builds cannot use the Secure Enclave or data protection).
    CfRef<CFErrorRef> error;
    key.reset(SecKeyCreateRandomKey(parameters.get(), error.out()));
    return key ? errSecSuccess : errorCode(error.get());
}

const QByteArray& probeMessage()
{
    static const QByteArray message("plank-device-key-probe-v1");
    return message;
}

}

QString DeviceKey::keyName(const QString& authority, int generation)
{
    return tagPrefix(authority) + QString::number(generation);
}

QString DeviceKey::publicKey() const
{
    KeychainNoUi noUi;
    Listing listing;
    listKeys(m_Authority, listing);
    if (listing.status != errSecSuccess) {
        // Locked keychain or no keychain: unbound sign-in, nothing deleted.
        qWarning() << "Remote access: device keys could not be listed, keychain status" << listing.status;
        return {};
    }

    const char* replaceWhy = nullptr;
    if (const Found* current = listing.current()) {
        if (listing.newestCount != 1) {
            replaceWhy = "ambiguous generation";
        } else if (!propertiesOk(current->key)) {
            replaceWhy = "unexpected properties";
        } else {
            OSStatus status = errSecSuccess;
            const QByteArray probe = signDer(current->key, probeMessage(), status);
            const QByteArray spki = probe.isEmpty() ? QByteArray() : publicSpki(current->key);
            if (!spki.isEmpty()) {
                qInfo() << "Remote access: using device key generation" << current->generation
                        << "in the login keychain";
                return QString::fromLatin1(spki.toBase64());
            }
            if (!probe.isEmpty() || !accessDenied(status)) {
                // Not an access problem: keep the key, sign in unbound now.
                qWarning() << "Remote access: device key generation" << current->generation
                           << "could not be used, keychain status" << status;
                return {};
            }
            replaceWhy = "not usable by this build without a keychain prompt";
            qInfo() << "Remote access: device key generation" << current->generation
                    << "is not usable by this build (keychain status" << status << "); replacing it";
        }
    }

    const int generation = listing.newest + 1;
    if (replaceWhy != nullptr) deleteAll(m_Authority, listing, replaceWhy);
    if (generation > MaxGeneration) {
        qWarning() << "Remote access: no device key generation left; signing in unbound";
        return {};
    }
    QByteArray createdSpki;
    {
        CfRef<SecKeyRef> created;
        const OSStatus status = createKey(m_Authority, generation, created);
        if (status != errSecSuccess) {
            qWarning() << "Remote access: device key not created in the login keychain, status" << status;
            return {};
        }
        createdSpki = publicSpki(created.get());
    }
    // Checked as sign() will find it: by listing, so a key the listing cannot
    // see (or see uniquely) is never bound to a session.
    Listing check;
    listKeys(m_Authority, check);
    const Found* key = check.status == errSecSuccess && check.newest == generation && check.newestCount == 1
            ? check.current() : nullptr;
    OSStatus status = check.status;
    QByteArray spki;
    if (key != nullptr && propertiesOk(key->key) && !signDer(key->key, probeMessage(), status).isEmpty())
        spki = publicSpki(key->key);
    // The key the listing finds must be the one just made, not another key
    // with the same label and tag.
    if (!spki.isEmpty() && spki != createdSpki) {
        qWarning() << "Remote access: listed device key is not the one just created";
        spki.clear();
    }
    if (spki.isEmpty()) {
        qWarning() << "Remote access: new device key generation" << generation
                   << "failed its check (keychain status" << status << "); removing it";
        const OSStatus deleted = deleteGeneration(m_Authority, generation);
        if (deleted != errSecSuccess) qWarning() << "Remote access: could not remove it, keychain status" << deleted;
        return {};
    }
    qInfo() << "Remote access: device key generation" << generation << "created in the login keychain";
    return QString::fromLatin1(spki.toBase64());
}

Signature DeviceKey::sign(const QByteArray& message) const
{
    if (message.isEmpty()) return {Signature::Failed, {}};
    KeychainNoUi noUi;
    Listing listing;
    listKeys(m_Authority, listing);
    if (listing.status != errSecSuccess) {
        // NoKey ends a bound session (a fresh sign-in follows); Failed keeps
        // it for a retry, so only a real keychain fault is Failed.
        if (accessDenied(listing.status)) return {Signature::NoKey, {}};
        qWarning() << "Remote access: device keys could not be listed, keychain status" << listing.status;
        return {Signature::Failed, {}};
    }
    const Found* current = listing.current();
    // No key, or one publicKey() would replace: no proof, so the bound
    // session is refused and ended rather than stuck.
    if (current == nullptr || listing.newestCount != 1 || !propertiesOk(current->key)) return {Signature::NoKey, {}};
    OSStatus status = errSecSuccess;
    const QByteArray der = signDer(current->key, message, status);
    if (!der.isEmpty()) return {Signature::Signed, QString::fromLatin1(der.toBase64())};
    if (accessDenied(status)) {
        qInfo() << "Remote access: device key generation" << current->generation
                << "is not usable by this build (keychain status" << status << "); a new sign-in is needed";
        return {Signature::NoKey, {}};
    }
    qWarning() << "Remote access: device key signing failed, keychain status" << status;
    return {Signature::Failed, {}};
}

void applyDeviceHooks(PlankBrokerClient::Config& config, bool withSigner)
{
    const DeviceKey key(QStringLiteral("%1:%2").arg(config.host.trimmed().toLower()).arg(config.port));
    config.devicePublicKey = [key]() { return key.publicKey(); };
    if (withSigner) config.deviceSigner = [key](const QByteArray& message) { return key.sign(message); };
}

}
