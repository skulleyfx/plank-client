#include "brokerdevicekey.h"

#include <QCryptographicHash>
#include <QDebug>
#include <cstring>
#include <utility>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <ncrypt.h>
#include <bcrypt.h>
#endif

namespace BrokerDeviceKey {

// Generation 1 keeps the original name; a key whose properties are wrong is
// left alone and a new one is created under the next generation's name.
QString WindowsKey::keyName(const QString& authority, int generation)
{
    return QStringLiteral("la.instinctual.PLANK.Client.device-proof.v%1.").arg(generation) +
            QString::fromLatin1(QCryptographicHash::hash(authority.trimmed().toLower().toUtf8(),
                                                         QCryptographicHash::Sha256).toHex());
}

#ifdef Q_OS_WIN
namespace {
struct Handle {
    NCRYPT_HANDLE value = 0;
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { if (value) NCryptFreeObject(value); }
    void take(Handle& other) { std::swap(value, other.value); }
};

// TPM first (platform crypto provider), then the software provider.
const wchar_t* const Providers[] = {MS_PLATFORM_CRYPTO_PROVIDER, MS_KEY_STORAGE_PROVIDER};
constexpr int MaxGeneration = 5;

bool isPlatform(const wchar_t* provider) { return provider == Providers[0]; }
bool missing(SECURITY_STATUS status) { return status == NTE_BAD_KEYSET || status == NTE_NOT_FOUND; }

// Non-exportable and signing-capable, else {}. A TPM key may not report these
// properties the way the software provider does, so the platform provider
// tolerates an unreadable property (its keys never leave the TPM) and only
// needs the signing flag among the usages; software keys must be signing-only.
QByteArray publicSpki(NCRYPT_KEY_HANDLE key, bool platform)
{
    DWORD size = 0, policy = 0, usage = 0, actual = 0;
    const bool policyRead = NCryptGetProperty(key, NCRYPT_EXPORT_POLICY_PROPERTY, reinterpret_cast<PBYTE>(&policy),
                                              sizeof(policy), &actual, 0) == ERROR_SUCCESS && actual == sizeof(policy);
    if (policyRead ? policy != 0 : !platform) return {};
    const bool usageRead = NCryptGetProperty(key, NCRYPT_KEY_USAGE_PROPERTY, reinterpret_cast<PBYTE>(&usage),
                                             sizeof(usage), &actual, 0) == ERROR_SUCCESS && actual == sizeof(usage);
    if (usageRead ? (platform ? (usage & NCRYPT_ALLOW_SIGNING_FLAG) == 0 : usage != NCRYPT_ALLOW_SIGNING_FLAG)
                  : !platform) return {};
    if (NCryptExportKey(key, 0, BCRYPT_ECCPUBLIC_BLOB, nullptr, nullptr, 0, &size, 0) != ERROR_SUCCESS ||
        size != sizeof(BCRYPT_ECCKEY_BLOB) + 64) return {};
    QByteArray blob(int(size), '\0');
    if (NCryptExportKey(key, 0, BCRYPT_ECCPUBLIC_BLOB, nullptr,
                        reinterpret_cast<PBYTE>(blob.data()), size, &actual, 0) != ERROR_SUCCESS || actual != size) return {};
    BCRYPT_ECCKEY_BLOB header {};
    std::memcpy(&header, blob.constData(), sizeof(header));
    if (header.dwMagic != BCRYPT_ECDSA_PUBLIC_P256_MAGIC || header.cbKey != 32) return {};
    return PlankBroker::p256Spki(QByteArray(1, '\x04') + blob.mid(sizeof(header)));
}

// Creates the key under name, TPM first. A provider that cannot create or
// finalize it (no TPM, policy) is skipped; a half-made key is deleted.
SECURITY_STATUS createKey(const QString& name, Handle& provider, Handle& key)
{
    const auto* nativeName = reinterpret_cast<const wchar_t*>(name.utf16());
    SECURITY_STATUS last = NTE_NOT_SUPPORTED;
    for (const wchar_t* providerName : Providers) {
        const bool platform = isPlatform(providerName);
        Handle p, k;
        last = NCryptOpenStorageProvider(&p.value, providerName, 0);
        if (last != ERROR_SUCCESS) continue;
        // No overwrite: a concurrent first sign-in must reopen the winning key.
        last = NCryptCreatePersistedKey(p.value, &k.value, NCRYPT_ECDSA_P256_ALGORITHM, nativeName, 0, 0);
        if (last == NTE_EXISTS) {
            last = NCryptOpenKey(p.value, &k.value, nativeName, 0, NCRYPT_SILENT_FLAG);
            if (last == ERROR_SUCCESS && !publicSpki(k.value, platform).isEmpty()) {
                provider.take(p); key.take(k);
                return ERROR_SUCCESS;
            }
            last = NTE_BAD_KEY;
            continue;
        }
        if (last != ERROR_SUCCESS) continue;
        DWORD exportPolicy = 0, usage = NCRYPT_ALLOW_SIGNING_FLAG;
        const SECURITY_STATUS e = NCryptSetProperty(k.value, NCRYPT_EXPORT_POLICY_PROPERTY,
                                                    reinterpret_cast<PBYTE>(&exportPolicy), sizeof(exportPolicy), 0);
        const SECURITY_STATUS u = NCryptSetProperty(k.value, NCRYPT_KEY_USAGE_PROPERTY,
                                                    reinterpret_cast<PBYTE>(&usage), sizeof(usage), 0);
        last = (e == ERROR_SUCCESS && u == ERROR_SUCCESS) || platform ? ERROR_SUCCESS : (e != ERROR_SUCCESS ? e : u);
        if (last == ERROR_SUCCESS) last = NCryptFinalizeKey(k.value, NCRYPT_SILENT_FLAG);
        if (last == ERROR_SUCCESS && publicSpki(k.value, platform).isEmpty()) last = NTE_BAD_KEY;
        if (last != ERROR_SUCCESS) {
            // Frees the handle too; k.value must not be freed again.
            if (NCryptDeleteKey(k.value, NCRYPT_SILENT_FLAG) == ERROR_SUCCESS) k.value = 0;
            qWarning() << "Remote access: device key not created in provider"
                       << (platform ? "TPM" : "software") << "status" << Qt::hex << quint32(last);
            continue;
        }
        provider.take(p); key.take(k);
        qInfo() << "Remote access: device key created in" << (platform ? "the TPM" : "the software key store");
        return ERROR_SUCCESS;
    }
    return last;
}

// Finds the current user's key in either provider, generation by generation.
// A key with bad properties is skipped with a warning (never silently used)
// and, when create is set, replaced under the next generation's name.
// ERROR_SUCCESS; NTE_NOT_FOUND (no key, none created); NTE_BAD_KEY (only bad
// keys exist and create is off); or the create error.
SECURITY_STATUS openKey(const QString& authority, Handle& provider, Handle& key, bool create)
{
    bool sawBad = false;
    for (int generation = 1; generation <= MaxGeneration; ++generation) {
        const QString name = WindowsKey::keyName(authority, generation);
        const auto* nativeName = reinterpret_cast<const wchar_t*>(name.utf16());
        bool exists = false;
        for (const wchar_t* providerName : Providers) {
            Handle p, k;
            if (NCryptOpenStorageProvider(&p.value, providerName, 0) != ERROR_SUCCESS) continue;
            // dwFlags 0 = the current user's key container (not machine scope).
            if (NCryptOpenKey(p.value, &k.value, nativeName, 0, NCRYPT_SILENT_FLAG) != ERROR_SUCCESS) continue;
            exists = true;
            if (!publicSpki(k.value, isPlatform(providerName)).isEmpty()) {
                provider.take(p); key.take(k);
                return ERROR_SUCCESS;
            }
            qWarning() << "Remote access: device key" << name
                       << "has unexpected properties (exportable or not signing); not using it";
            break;
        }
        if (exists) { sawBad = true; continue; }
        if (!create) return sawBad ? NTE_BAD_KEY : NTE_NOT_FOUND;
        if (sawBad) qWarning() << "Remote access: creating a new device key under a new name";
        return createKey(name, provider, key);
    }
    return create ? NTE_BAD_KEY : (sawBad ? NTE_BAD_KEY : NTE_NOT_FOUND);
}
}
#endif

QString WindowsKey::publicKey() const
{
#ifdef Q_OS_WIN
    Handle provider, key;
    const auto status = openKey(m_Authority, provider, key, true);
    if (status != ERROR_SUCCESS) {
        qWarning() << "Remote access: device key unavailable, CNG status" << Qt::hex << quint32(status);
        return {};
    }
    // openKey already validated the key (properties and P-256 public blob).
    return QString::fromLatin1(publicSpki(key.value, true).toBase64());
#else
    return {};
#endif
}

PlankBrokerClient::DeviceSignature WindowsKey::sign(const QByteArray& message) const
{
    using Signature = PlankBrokerClient::DeviceSignature;
#ifdef Q_OS_WIN
    if (message.isEmpty()) return {Signature::Failed, {}};
    Handle provider, key;
    const auto status = openKey(m_Authority, provider, key, false);
    // No key, or only keys with bad properties (a re-sign-in makes a new one):
    // no proof, so a bound session is refused and ended rather than stuck.
    if (missing(status) || status == NTE_BAD_KEY) return {Signature::NoKey, {}};
    if (status != ERROR_SUCCESS) return {Signature::Failed, {}};
    QByteArray hash = QCryptographicHash::hash(message, QCryptographicHash::Sha256);
    QByteArray raw(64, '\0');
    DWORD actual = 0;
    if (NCryptSignHash(key.value, nullptr, reinterpret_cast<PBYTE>(hash.data()), DWORD(hash.size()),
                       reinterpret_cast<PBYTE>(raw.data()), DWORD(raw.size()), &actual,
                       NCRYPT_SILENT_FLAG) != ERROR_SUCCESS || actual != 64 ||
        NCryptVerifySignature(key.value, nullptr, reinterpret_cast<PBYTE>(hash.data()), DWORD(hash.size()),
                              reinterpret_cast<PBYTE>(raw.data()), DWORD(raw.size()), 0) != ERROR_SUCCESS)
        return {Signature::Failed, {}};
    const QByteArray der = PlankBroker::ecdsaDer(raw);
    return der.isEmpty() ? Signature{Signature::Failed, {}} :
                           Signature{Signature::Signed, QString::fromLatin1(der.toBase64())};
#else
    Q_UNUSED(message)
    return {Signature::NoKey, {}};
#endif
}

void applyDeviceHooks(PlankBrokerClient::Config& config, bool withSigner)
{
#ifdef Q_OS_WIN
    const WindowsKey key(QStringLiteral("%1:%2").arg(config.host.trimmed().toLower()).arg(config.port));
    config.devicePublicKey = [key]() { return key.publicKey(); };
    if (withSigner) config.deviceSigner = [key](const QByteArray& message) { return key.sign(message); };
#else
    Q_UNUSED(config)
    Q_UNUSED(withSigner)
#endif
}

}
