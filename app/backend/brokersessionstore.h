#pragma once

// Remembers a device-bound broker session across PLANK restarts, so people
// are not asked for the password every time they open the app (the broker
// keeps the session for days and renews the AD ticket).
//
// Ported in spirit from the Fernweh client (Finn Jaeger, GPLv3):
// app/backend/brokersessionstore.{h,cpp}.
//
// What is stored: the broker's opaque session token, the confirmed user name
// and the device-bound flag, together with the broker address and the SHA-256
// of the SPKI pin list they belong to -- never a password. A record whose
// address or pins no longer match, or that cannot be read, is deleted.
//
// Implementations (exactly one is built):
// - brokersessionstore_win.cpp: the JSON is protected with DPAPI
//   (CryptProtectData, current user scope, the address and pin id as optional
//   entropy) and written to <AppLocalData>/broker-sessions/<sha256(address)>.dat.
// - brokersessionstore_mac.mm: the JSON is a generic-password item in the
//   user's login keychain (service PLANK_BROKER_KEYCHAIN_SERVICE, account =
//   the normalized broker address), this device only, not synchronized, never
//   with a keychain UI prompt.
// - brokersessionstore_linux.cpp (Linux with libsecret): the JSON is the
//   secret of an item in the user's default freedesktop Secret Service
//   collection (schema "la.instinctual.PLANK.BrokerSession", attribute
//   "broker" = the normalized broker address, "machine" = a hash of the
//   machine id). isAvailable() is false when no Secret Service runs or can be
//   started on the session bus. Never prompts: a locked keyring counts as
//   absent and is never written to; each call is bounded by a timeout. Only
//   device-bound records are written, so without a TPM key nothing is kept.
// - brokersessionstore_other.cpp: nothing is persisted (isAvailable() false).

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QString>
#include <QStringList>

namespace BrokerSessionStore {

struct Saved
{
    QString username;
    QString token;
    bool deviceBound = false;
};

// Seals/unseals bytes for the current user for the file-based store
// (saveTo/loadFrom). Real: DPAPI (Windows). Tests: fake. Unused on macOS.
class Protector
{
public:
    virtual ~Protector() = default;
    virtual bool protect(const QByteArray& plain, const QByteArray& entropy, QByteArray& sealed) = 0;
    virtual bool unprotect(const QByteArray& sealed, const QByteArray& entropy, QByteArray& plain) = 0;
};

inline QString normalizedAddress(const QString& address) { return address.trimmed().toLower(); }

// Identifies the pin set (order and case independent).
inline QString pinsId(QStringList pins)
{
    for (QString& pin : pins) pin = pin.trimmed().toLower();
    pins.sort();
    return QString::fromLatin1(QCryptographicHash::hash(pins.join(QLatin1Char('\n')).toUtf8(),
                                                        QCryptographicHash::Sha256).toHex());
}

inline QByteArray entropyFor(const QString& address, const QString& pins)
{
    return (normalizedAddress(address) + QLatin1Char('|') + pins).toUtf8();
}

inline QByteArray encode(const QString& address, const QString& pins, const Saved& saved)
{
    QJsonObject object;
    object.insert(QStringLiteral("v"), 1);
    object.insert(QStringLiteral("broker"), normalizedAddress(address));
    object.insert(QStringLiteral("pins"), pins);
    object.insert(QStringLiteral("device_bound"), saved.deviceBound);
    object.insert(QStringLiteral("user"), saved.username);
    object.insert(QStringLiteral("token"), saved.token);
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

// Upper bounds for a stored record (plain JSON, and sealed bytes or keychain data).
constexpr int MaxPlainSize = 4096;
constexpr int MaxStoredSize = 16384;

inline bool decode(const QByteArray& data, const QString& address, const QString& pins, Saved& saved)
{
    saved = Saved();
    if (data.isEmpty() || data.size() > MaxPlainSize) return false;
    QJsonParseError error {};
    const QJsonDocument document = QJsonDocument::fromJson(data, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) return false;
    const QJsonObject object = document.object();
    if (object.value(QStringLiteral("v")).toInt() != 1 ||
            !object.value(QStringLiteral("device_bound")).isBool() ||
            object.value(QStringLiteral("broker")).toString() != normalizedAddress(address) ||
            object.value(QStringLiteral("pins")).toString() != pins) return false;
    const QString username = object.value(QStringLiteral("user")).toString();
    const QString token = object.value(QStringLiteral("token")).toString();
    if (username.isEmpty() || username.size() > 255 || token.isEmpty() || token.size() > 512) return false;
    for (const QChar c : token) {
        if (c.unicode() < 0x21 || c.unicode() > 0x7e) return false;
    }
    saved.username = username;
    saved.token = token;
    saved.deviceBound = object.value(QStringLiteral("device_bound")).toBool();
    return true;
}

inline QString pathFor(const QString& directory, const QString& address)
{
    if (directory.isEmpty() || address.trimmed().isEmpty()) return QString();
    return QDir(directory).filePath(QString::fromLatin1(
        QCryptographicHash::hash(normalizedAddress(address).toUtf8(), QCryptographicHash::Sha256).toHex()) +
        QStringLiteral(".dat"));
}

inline void clearIn(const QString& directory, const QString& address)
{
    const QString path = pathFor(directory, address);
    if (!path.isEmpty()) QFile::remove(path);
}

// Deletes every stored record except the one for keepAddress (empty: all),
// so no old session for another broker or a changed address lingers.
inline void clearOthersIn(const QString& directory, const QString& keepAddress)
{
    if (directory.isEmpty()) return;
    const QString keep = keepAddress.trimmed().isEmpty() ? QString() : QFileInfo(pathFor(directory, keepAddress)).fileName();
    const QDir dir(directory);
    for (const QString& name : dir.entryList({QStringLiteral("*.dat")}, QDir::Files)) {
        if (name != keep) QFile::remove(dir.filePath(name));
    }
}

inline bool saveTo(const QString& directory, Protector& protector, const QString& address,
                   const QStringList& pins, const Saved& saved)
{
    const QString path = pathFor(directory, address);
    if (path.isEmpty() || saved.username.isEmpty() || saved.token.isEmpty()) return false;
    const QString pinSet = pinsId(pins);
    QByteArray plain = encode(address, pinSet, saved);
    QByteArray sealed;
    const bool sealedOk = plain.size() <= MaxPlainSize && protector.protect(plain, entropyFor(address, pinSet), sealed);
    plain.fill('\0');
    if (!sealedOk || sealed.isEmpty()) return false;
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(sealed) == sealed.size() && file.commit();
}

// false when nothing usable is stored; an unreadable, undecryptable or
// mismatching (other address / other pins) record is deleted.
inline bool loadFrom(const QString& directory, Protector& protector, const QString& address,
                     const QStringList& pins, Saved& saved)
{
    saved = Saved();
    const QString path = pathFor(directory, address);
    if (path.isEmpty()) return false;
    QFile file(path);
    if (!file.exists()) return false;
    if (!file.open(QIODevice::ReadOnly) || file.size() <= 0 || file.size() > MaxStoredSize) {
        file.close();
        clearIn(directory, address);
        return false;
    }
    const QByteArray sealed = file.readAll();
    file.close();
    const QString pinSet = pinsId(pins);
    QByteArray plain;
    const bool ok = protector.unprotect(sealed, entropyFor(address, pinSet), plain) &&
            decode(plain, address, pinSet, saved);
    plain.fill('\0');
    if (!ok) {
        saved = Saved();
        clearIn(directory, address);
    }
    return ok;
}

// The real store: DPAPI under <AppLocalData>/broker-sessions on Windows; the
// login keychain on macOS; the Secret Service on Linux (with libsecret);
// unavailable (never persists) elsewhere.
bool isAvailable();
bool save(const QString& address, const QStringList& pins, const Saved& saved);
bool load(const QString& address, const QStringList& pins, Saved& saved);
void clear(const QString& address);
void clearAllExcept(const QString& keepAddress);

}
