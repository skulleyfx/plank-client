#include "brokersessionstore.h"

#include <QStandardPaths>

#ifdef Q_OS_WIN
#include <windows.h>
#include <wincrypt.h>
#include <dpapi.h>
#endif

namespace BrokerSessionStore {

#ifdef Q_OS_WIN

namespace {

QString directory()
{
    const QString root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return root.isEmpty() ? QString() : QDir(root).filePath(QStringLiteral("broker-sessions"));
}

DATA_BLOB blobOf(const QByteArray& data)
{
    return {static_cast<DWORD>(data.size()), reinterpret_cast<BYTE*>(const_cast<char*>(data.constData()))};
}

// DPAPI, current user (no CRYPTPROTECT_LOCAL_MACHINE), never prompts.
class DpapiProtector : public Protector
{
public:
    bool protect(const QByteArray& plain, const QByteArray& entropy, QByteArray& sealed) override
    {
        DATA_BLOB input = blobOf(plain), extra = blobOf(entropy), output {};
        if (!CryptProtectData(&input, L"PLANK broker session", &extra, nullptr, nullptr,
                              CRYPTPROTECT_UI_FORBIDDEN, &output) || output.pbData == nullptr) {
            if (output.pbData != nullptr) LocalFree(output.pbData);
            return false;
        }
        sealed = QByteArray(reinterpret_cast<const char*>(output.pbData), int(output.cbData));
        SecureZeroMemory(output.pbData, output.cbData);
        LocalFree(output.pbData);
        return true;
    }
    bool unprotect(const QByteArray& sealed, const QByteArray& entropy, QByteArray& plain) override
    {
        DATA_BLOB input = blobOf(sealed), extra = blobOf(entropy), output {};
        if (!CryptUnprotectData(&input, nullptr, &extra, nullptr, nullptr,
                                CRYPTPROTECT_UI_FORBIDDEN, &output) || output.pbData == nullptr) {
            if (output.pbData != nullptr) LocalFree(output.pbData);
            return false;
        }
        plain = QByteArray(reinterpret_cast<const char*>(output.pbData), int(output.cbData));
        SecureZeroMemory(output.pbData, output.cbData);
        LocalFree(output.pbData);
        return true;
    }
};

}

bool isAvailable() { return !directory().isEmpty(); }

bool save(const QString& address, const QStringList& pins, const Saved& saved)
{
    DpapiProtector protector;
    return saveTo(directory(), protector, address, pins, saved);
}

bool load(const QString& address, const QStringList& pins, Saved& saved)
{
    DpapiProtector protector;
    return loadFrom(directory(), protector, address, pins, saved);
}

void clear(const QString& address) { clearIn(directory(), address); }
void clearAllExcept(const QString& keepAddress) { clearOthersIn(directory(), keepAddress); }

#else

bool isAvailable() { return false; }
bool save(const QString&, const QStringList&, const Saved&) { return false; }
bool load(const QString&, const QStringList&, Saved& saved) { saved = Saved(); return false; }
void clear(const QString&) {}
void clearAllExcept(const QString&) {}

#endif

}
