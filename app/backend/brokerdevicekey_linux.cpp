#include "brokerdevicekey.h"
#include "brokertpmkeyfile.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QStandardPaths>
#include <QStringList>
#include <QThread>
#include <QVector>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <tss2/tss2_esys.h>
#include <tss2/tss2_mu.h>
#include <tss2/tss2_rc.h>
#include <tss2/tss2_tcti.h>
#include <tss2/tss2_tcti_device.h>

// Linux implementation: an ECDSA P-256 signing key created inside the TPM
// (tpm2-tss ESAPI over the kernel resource manager /dev/tpmrm0, device TCTI
// linked directly). Built only on Linux when tpm2-tss is found; see
// brokerdevicekey.h.
//
// The key is a child of the owner hierarchy's standard ECC storage primary
// (the TCG SRK template, re-derived from the owner seed on demand, empty
// owner auth). Attributes: sign, fixedTPM, fixedParent, sensitiveDataOrigin,
// userWithAuth, noDA; not decrypt, not restricted; scheme ECDSA-SHA256. The
// private part never leaves the TPM in the clear: TPM2_Create returns it
// wrapped by the primary, and that blob plus the public area is what is
// stored, per user and TPM, in <AppLocalData>/broker-keys/<keyName>.tpm
// (file 0600, directory 0700). The key name carries a tag of this TPM's
// storage primary, so in a home shared between machines (even clones with the
// same machine id) a key of another TPM is never a candidate here and never
// pruned. Each use loads it under the primary and signs in the TPM.
//
// Lasting reasons for no key (no TPM, /dev/tpmrm0 not accessible because the
// user is not in the tss group, an owner hierarchy that needs a password):
// sign-in is unbound and sign() is NoKey, exactly like a platform
// without a device key. A passing TPM problem (busy, retry, transport error)
// is Failed, so a bound session is kept. There is no software fallback.

namespace BrokerDeviceKey {

namespace {

const char* const TpmDevice = "/dev/tpmrm0";
constexpr int MaxGeneration = 16;

// Unavailable: a lasting reason for no key. Failed: passing, try again later.
enum class Status { Ok, Missing, Bad, Unavailable, Failed };

QString rcText(TSS2_RC rc) { return QString::fromLatin1(Tss2_RC_Decode(rc)); }

bool tpmLayer(TSS2_RC rc) { return (rc & TSS2_RC_LAYER_MASK) == TSS2_TPM_RC_LAYER; }

// A TPM warning (retry, yielded, testing, out of memory, lockout...) or a
// TSS/transport error: passing. Any other TPM error is about the request.
bool transient(TSS2_RC rc)
{
    if (!tpmLayer(rc)) return true;
    // Failure mode (self-test failed, firmware trouble): not about the key or
    // the owner password; it may clear after a reset.
    if (rc == TPM2_RC_FAILURE) return true;
    return (rc & (TPM2_RC_VER1 | TPM2_RC_FMT1 | 0x800)) == TPM2_RC_WARN;
}

void warnOnce(bool& said, const QString& text)
{
    if (said) return;
    said = true;
    qWarning().noquote() << "Remote access:" << text;
}

TPM2B_PUBLIC srkTemplate()
{
    TPM2B_PUBLIC t {};
    TPMT_PUBLIC& p = t.publicArea;
    p.type = TPM2_ALG_ECC;
    p.nameAlg = TPM2_ALG_SHA256;
    p.objectAttributes = TPMA_OBJECT_FIXEDTPM | TPMA_OBJECT_FIXEDPARENT | TPMA_OBJECT_SENSITIVEDATAORIGIN |
            TPMA_OBJECT_USERWITHAUTH | TPMA_OBJECT_NODA | TPMA_OBJECT_RESTRICTED | TPMA_OBJECT_DECRYPT;
    p.parameters.eccDetail.symmetric.algorithm = TPM2_ALG_AES;
    p.parameters.eccDetail.symmetric.keyBits.aes = 128;
    p.parameters.eccDetail.symmetric.mode.aes = TPM2_ALG_CFB;
    p.parameters.eccDetail.scheme.scheme = TPM2_ALG_NULL;
    p.parameters.eccDetail.curveID = TPM2_ECC_NIST_P256;
    p.parameters.eccDetail.kdf.scheme = TPM2_ALG_NULL;
    // TCG EK/SRK template: unique x and y are 32 zero bytes.
    p.unique.ecc.x.size = 32;
    p.unique.ecc.y.size = 32;
    return t;
}

constexpr TPMA_OBJECT RequiredAttributes = TPMA_OBJECT_SIGN_ENCRYPT | TPMA_OBJECT_FIXEDTPM | TPMA_OBJECT_FIXEDPARENT |
        TPMA_OBJECT_SENSITIVEDATAORIGIN | TPMA_OBJECT_USERWITHAUTH;
constexpr TPMA_OBJECT ForbiddenAttributes = TPMA_OBJECT_DECRYPT | TPMA_OBJECT_RESTRICTED;

TPM2B_PUBLIC signingTemplate()
{
    TPM2B_PUBLIC t {};
    TPMT_PUBLIC& p = t.publicArea;
    p.type = TPM2_ALG_ECC;
    p.nameAlg = TPM2_ALG_SHA256;
    p.objectAttributes = RequiredAttributes | TPMA_OBJECT_NODA;
    p.parameters.eccDetail.symmetric.algorithm = TPM2_ALG_NULL;
    p.parameters.eccDetail.scheme.scheme = TPM2_ALG_ECDSA;
    p.parameters.eccDetail.scheme.details.ecdsa.hashAlg = TPM2_ALG_SHA256;
    p.parameters.eccDetail.curveID = TPM2_ECC_NIST_P256;
    p.parameters.eccDetail.kdf.scheme = TPM2_ALG_NULL;
    return t;
}

QByteArray spkiOf(const TPMT_PUBLIC& p)
{
    return BrokerTpmKeyFile::spkiFromPoint(
        QByteArray(reinterpret_cast<const char*>(p.unique.ecc.x.buffer), p.unique.ecc.x.size),
        QByteArray(reinterpret_cast<const char*>(p.unique.ecc.y.buffer), p.unique.ecc.y.size));
}

// Signing-only, non-duplicable P-256 ECDSA key with no policy, else false.
bool acceptable(const TPMT_PUBLIC& p)
{
    const TPMA_OBJECT a = p.objectAttributes;
    return p.type == TPM2_ALG_ECC && p.nameAlg == TPM2_ALG_SHA256 && p.authPolicy.size == 0 &&
            (a & RequiredAttributes) == RequiredAttributes && (a & ForbiddenAttributes) == 0 &&
            (a & TPMA_OBJECT_ENCRYPTEDDUPLICATION) == 0 &&
            p.parameters.eccDetail.curveID == TPM2_ECC_NIST_P256 &&
            p.parameters.eccDetail.scheme.scheme == TPM2_ALG_ECDSA &&
            p.parameters.eccDetail.scheme.details.ecdsa.hashAlg == TPM2_ALG_SHA256 &&
            p.parameters.eccDetail.kdf.scheme == TPM2_ALG_NULL &&
            p.parameters.eccDetail.symmetric.algorithm == TPM2_ALG_NULL &&
            !spkiOf(p).isEmpty();
}

// One process-wide TPM connection with the storage primary loaded (deriving
// the primary is the slow step). Guarded by mutex(); closed on any transport
// error, and reopened (primary rebuilt) when a key load looks stale.
class Tpm
{
public:
    enum class Open { Ok, Absent, Transient };

    ~Tpm() { close(); }

    Open open()
    {
        if (m_Esys != nullptr && m_Primary != ESYS_TR_NONE) return Open::Ok;
        close();
        if (::access(TpmDevice, F_OK) != 0) {
            warnOnce(m_SaidMissing, QStringLiteral("no TPM resource manager (%1); device key unavailable, "
                                                   "sessions stay unbound").arg(QLatin1String(TpmDevice)));
            return Open::Absent;
        }
        if (::access(TpmDevice, R_OK | W_OK) != 0) {
            if (errno == EACCES || errno == EPERM || errno == EROFS) {
                warnOnce(m_SaidDenied, QStringLiteral("%1 is not accessible to this user (is the user in the "
                                                      "tss group?); device key unavailable, sessions stay unbound")
                         .arg(QLatin1String(TpmDevice)));
                return Open::Absent;
            }
            return Open::Transient;
        }
        size_t size = 0;
        TSS2_RC rc = Tss2_Tcti_Device_Init(nullptr, &size, TpmDevice);
        if (rc == TSS2_RC_SUCCESS && size > 0) {
            m_Tcti = static_cast<TSS2_TCTI_CONTEXT*>(std::calloc(1, size));
            rc = m_Tcti == nullptr ? TSS2_TCTI_RC_MEMORY : Tss2_Tcti_Device_Init(m_Tcti, &size, TpmDevice);
            if (rc != TSS2_RC_SUCCESS) {
                std::free(m_Tcti);
                m_Tcti = nullptr;
            }
        }
        if (rc == TSS2_RC_SUCCESS) rc = Esys_Initialize(&m_Esys, m_Tcti, nullptr);
        if (rc != TSS2_RC_SUCCESS) {
            qWarning().noquote() << "Remote access: could not open the TPM now:" << rcText(rc);
            close();
            return Open::Transient;
        }
        TPM2B_SENSITIVE_CREATE sensitive {};
        const TPM2B_PUBLIC templ = srkTemplate();
        const TPM2B_DATA outside {};
        const TPML_PCR_SELECTION pcrs {};
        TPM2B_PUBLIC* outPublic = nullptr;
        TPM2B_CREATION_DATA* creationData = nullptr;
        TPM2B_DIGEST* creationHash = nullptr;
        TPMT_TK_CREATION* ticket = nullptr;
        rc = Esys_CreatePrimary(m_Esys, ESYS_TR_RH_OWNER, ESYS_TR_PASSWORD, ESYS_TR_NONE, ESYS_TR_NONE,
                                &sensitive, &templ, &outside, &pcrs, &m_Primary,
                                &outPublic, &creationData, &creationHash, &ticket);
        // This TPM's identity for key names: the storage primary's public
        // point, fixed by the owner seed (a TPM clear changes it).
        m_Tag.clear();
        if (rc == TSS2_RC_SUCCESS && outPublic != nullptr) {
            const TPMS_ECC_POINT& point = outPublic->publicArea.unique.ecc;
            const QByteArray bytes = QByteArray(reinterpret_cast<const char*>(point.x.buffer), point.x.size) +
                    QByteArray(reinterpret_cast<const char*>(point.y.buffer), point.y.size);
            m_Tag = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex().left(16));
        }
        Esys_Free(outPublic);
        Esys_Free(creationData);
        Esys_Free(creationHash);
        Esys_Free(ticket);
        if (rc == TSS2_RC_SUCCESS && m_Tag.isEmpty()) {
            qWarning() << "Remote access: the TPM storage key has no public point";
            close();
            return Open::Transient;
        }
        if (rc != TSS2_RC_SUCCESS) {
            m_Primary = ESYS_TR_NONE;
            close();
            if (transient(rc)) {
                qWarning().noquote() << "Remote access: the TPM is busy deriving its storage key:" << rcText(rc);
                return Open::Transient;
            }
            warnOnce(m_SaidPrimary, QStringLiteral("could not derive the TPM storage key (%1; an owner password "
                                                   "set on the TPM prevents this); device key unavailable")
                     .arg(rcText(rc)));
            return Open::Absent;
        }
        return Open::Ok;
    }

    void close()
    {
        if (m_Esys != nullptr && m_Primary != ESYS_TR_NONE) Esys_FlushContext(m_Esys, m_Primary);
        m_Primary = ESYS_TR_NONE;
        m_Tag.clear();
        if (m_Esys != nullptr) Esys_Finalize(&m_Esys);
        m_Esys = nullptr;
        if (m_Tcti != nullptr) {
            Tss2_Tcti_Finalize(m_Tcti);
            std::free(m_Tcti);
        }
        m_Tcti = nullptr;
    }

    // Drops the connection after a transport/TSS error so the next call reconnects.
    void afterError(TSS2_RC rc)
    {
        if (!tpmLayer(rc)) close();
    }

    ESYS_CONTEXT* esys() const { return m_Esys; }
    ESYS_TR primary() const { return m_Primary; }
    // Empty unless open.
    const QString& tag() const { return m_Tag; }

private:
    QString m_Tag;
    TSS2_TCTI_CONTEXT* m_Tcti = nullptr;
    ESYS_CONTEXT* m_Esys = nullptr;
    ESYS_TR m_Primary = ESYS_TR_NONE;
    bool m_SaidMissing = false, m_SaidDenied = false, m_SaidPrimary = false;
};

QMutex& mutex()
{
    static QMutex m;
    return m;
}

Tpm& tpm()
{
    static Tpm t;
    return t;
}

}

// Carries the tag of the open TPM (see above); empty while no TPM is open,
// then there is no key. Call with mutex() held.
QString DeviceKey::keyName(const QString& authority, int generation)
{
    const QString& tpmTag = tpm().tag();
    if (tpmTag.isEmpty()) return {};
    return QStringLiteral("la.instinctual.PLANK.Client.device-proof.v%1.").arg(generation) +
            QString::fromLatin1(QCryptographicHash::hash(authority.trimmed().toLower().toUtf8(),
                                                         QCryptographicHash::Sha256).toHex()) +
            QLatin1Char('.') + tpmTag;
}

namespace {

QString keyDirectory()
{
    const QString root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return root.isEmpty() ? QString() : QDir(root).filePath(QStringLiteral("broker-keys"));
}

QString keyPath(const QString& authority, int generation)
{
    const QString dir = keyDirectory();
    const QString name = DeviceKey::keyName(authority, generation);
    return dir.isEmpty() || name.isEmpty() ? QString() : QDir(dir).filePath(name + QStringLiteral(".tpm"));
}

bool exists(const QString& path)
{
    struct stat st {};
    return !path.isEmpty() && ::lstat(QFile::encodeName(path).constData(), &st) == 0;
}

int highestGeneration(const QString& authority)
{
    int highest = 0;
    for (int generation = 1; generation <= MaxGeneration; ++generation) {
        if (exists(keyPath(authority, generation))) highest = generation;
    }
    return highest;
}

struct KeyBlob
{
    TPM2B_PUBLIC pub {};
    TPM2B_PRIVATE priv {};
    dev_t device = 0; // identity of the file it was read from
    ino_t inode = 0;
};

// Good; Untrusted (not a regular file of this user, mode or size wrong,
// unreadable: never used, never deleted); Malformed (this user's own file,
// but it can never be a usable key: bad framing or properties).
enum class FileCheck { Good, Untrusted, Malformed };

FileCheck readKeyFile(const QString& path, KeyBlob& blob, QString& why)
{
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) { why = QStringLiteral("unreadable"); return FileCheck::Untrusted; }
    struct stat st {};
    QByteArray data;
    bool ok = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == ::geteuid() &&
            (st.st_mode & 077) == 0 && st.st_size > 0 && st.st_size <= BrokerTpmKeyFile::MaxFileSize;
    if (!ok) why = QStringLiteral("wrong owner, mode or size");
    blob.device = st.st_dev;
    blob.inode = st.st_ino;
    if (ok) {
        data.resize(int(st.st_size));
        qint64 done = 0;
        while (done < data.size()) {
            const ssize_t n = ::read(fd, data.data() + done, size_t(data.size() - done));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            done += n;
        }
        ok = done == data.size();
        if (!ok) why = QStringLiteral("short read");
    }
    ::close(fd);
    if (!ok) return FileCheck::Untrusted;
    QByteArray pub, priv;
    if (!BrokerTpmKeyFile::unpack(data, pub, priv)) { why = QStringLiteral("bad format"); return FileCheck::Malformed; }
    size_t offset = 0;
    if (Tss2_MU_TPM2B_PUBLIC_Unmarshal(reinterpret_cast<const uint8_t*>(pub.constData()), size_t(pub.size()),
                                       &offset, &blob.pub) != TSS2_RC_SUCCESS || offset != size_t(pub.size())) {
        why = QStringLiteral("bad public area");
        return FileCheck::Malformed;
    }
    offset = 0;
    if (Tss2_MU_TPM2B_PRIVATE_Unmarshal(reinterpret_cast<const uint8_t*>(priv.constData()), size_t(priv.size()),
                                        &offset, &blob.priv) != TSS2_RC_SUCCESS || offset != size_t(priv.size())) {
        why = QStringLiteral("bad private blob");
        return FileCheck::Malformed;
    }
    if (!acceptable(blob.pub.publicArea)) {
        why = QStringLiteral("unexpected properties (not a signing-only P-256 ECDSA TPM key)");
        return FileCheck::Malformed;
    }
    return FileCheck::Good;
}

// A key file judged unusable: which file exactly, and under which name.
struct Unusable
{
    int generation = 0;
    QString path;
    dev_t device = 0;
    ino_t inode = 0;
};

// Removes one of this user's own key files that is proven unusable (it can
// never load in this TPM). Only the very file that was judged (same device
// and inode: another instance may have replaced it with a fresh key since),
// a regular file owned by this user, is removed.
void pruneKeyFile(const Unusable& judged)
{
    const QString& path = judged.path;
    const QByteArray native = QFile::encodeName(path);
    struct stat st {};
    if (::lstat(native.constData(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid() ||
            st.st_dev != judged.device || st.st_ino != judged.inode) return;
    if (::unlink(native.constData()) == 0) {
        qInfo().noquote() << "Remote access: removed unusable device key" << QFileInfo(path).completeBaseName();
    }
}

// Writes the file without ever replacing an existing one (a concurrent first
// sign-in keeps the winner's key). Ok, Missing (lost the race: reread), or Failed.
Status writeKeyFile(const QString& path, const KeyBlob& blob)
{
    uint8_t pub[sizeof(TPM2B_PUBLIC)];
    uint8_t priv[sizeof(TPM2B_PRIVATE)];
    size_t pubSize = 0, privSize = 0;
    if (Tss2_MU_TPM2B_PUBLIC_Marshal(&blob.pub, pub, sizeof(pub), &pubSize) != TSS2_RC_SUCCESS ||
        Tss2_MU_TPM2B_PRIVATE_Marshal(&blob.priv, priv, sizeof(priv), &privSize) != TSS2_RC_SUCCESS) return Status::Failed;
    const QByteArray data = BrokerTpmKeyFile::pack(QByteArray(reinterpret_cast<const char*>(pub), int(pubSize)),
                                                   QByteArray(reinterpret_cast<const char*>(priv), int(privSize)));
    if (data.isEmpty()) return Status::Failed;

    const QString dir = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(dir) || ::chmod(QFile::encodeName(dir).constData(), 0700) != 0) {
        qWarning() << "Remote access: could not prepare the device key directory";
        return Status::Failed;
    }
    const QByteArray finalName = QFile::encodeName(path);
    const QByteArray tempName = finalName + ".tmp." + QByteArray::number(qint64(::getpid()));
    ::unlink(tempName.constData());
    const int fd = ::open(tempName.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return Status::Failed;
    qint64 done = 0;
    while (done < data.size()) {
        const ssize_t n = ::write(fd, data.constData() + done, size_t(data.size() - done));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        done += n;
    }
    const bool written = done == data.size() && ::fsync(fd) == 0;
    ::close(fd);
    Status status = Status::Failed;
    if (written) {
        // link() fails with EEXIST instead of overwriting.
        if (::link(tempName.constData(), finalName.constData()) == 0) status = Status::Ok;
        else if (errno == EEXIST) status = Status::Missing;
    }
    ::unlink(tempName.constData());
    return status;
}

// After a non-transient error that a stale primary could explain (the
// resource manager was reset, the machine resumed from hibernation): reopen
// the TPM and rebuild the primary, once per operation. false: could not.
bool refresh(Tpm& t, bool& refreshed)
{
    if (refreshed) return false;
    refreshed = true;
    t.close();
    return t.open() == Tpm::Open::Ok;
}

// Loads blob under the primary; on Ok handle must be flushed by the caller.
// Bad only when the load still fails with a fresh primary.
Status loadKey(Tpm& t, const KeyBlob& blob, ESYS_TR& handle, const QString& name, bool& refreshed)
{
    for (;;) {
        handle = ESYS_TR_NONE;
        const TSS2_RC rc = Esys_Load(t.esys(), t.primary(), ESYS_TR_PASSWORD, ESYS_TR_NONE, ESYS_TR_NONE,
                                     &blob.priv, &blob.pub, &handle);
        if (rc == TSS2_RC_SUCCESS) return Status::Ok;
        handle = ESYS_TR_NONE;
        t.afterError(rc);
        if (transient(rc)) {
            qWarning().noquote() << "Remote access: TPM busy or unreachable loading the device key:" << rcText(rc);
            return Status::Failed;
        }
        const bool wasRefreshed = refreshed;
        if (!wasRefreshed) {
            if (refresh(t, refreshed)) continue;
            return Status::Failed;
        }
        qWarning().noquote() << "Remote access: device key" << name << "does not load in this TPM ("
                             << rcText(rc) << "); not using it";
        return Status::Bad;
    }
}

Status createKey(Tpm& t, const QString& path, KeyBlob& blob, bool& refreshed)
{
    for (;;) {
        TPM2B_SENSITIVE_CREATE sensitive {}; // empty auth, the TPM generates the key
        const TPM2B_PUBLIC templ = signingTemplate();
        const TPM2B_DATA outside {};
        const TPML_PCR_SELECTION pcrs {};
        TPM2B_PRIVATE* outPrivate = nullptr;
        TPM2B_PUBLIC* outPublic = nullptr;
        TPM2B_CREATION_DATA* creationData = nullptr;
        TPM2B_DIGEST* creationHash = nullptr;
        TPMT_TK_CREATION* ticket = nullptr;
        const TSS2_RC rc = Esys_Create(t.esys(), t.primary(), ESYS_TR_PASSWORD, ESYS_TR_NONE, ESYS_TR_NONE,
                                       &sensitive, &templ, &outside, &pcrs,
                                       &outPrivate, &outPublic, &creationData, &creationHash, &ticket);
        if (rc == TSS2_RC_SUCCESS && outPrivate != nullptr && outPublic != nullptr) {
            blob.priv = *outPrivate;
            blob.pub = *outPublic;
        }
        Esys_Free(outPrivate);
        Esys_Free(outPublic);
        Esys_Free(creationData);
        Esys_Free(creationHash);
        Esys_Free(ticket);
        if (rc != TSS2_RC_SUCCESS) {
            t.afterError(rc);
            if (!transient(rc) && refresh(t, refreshed)) continue;
            qWarning().noquote() << "Remote access: the TPM could not create a device key:" << rcText(rc);
            return Status::Failed;
        }
        break;
    }
    if (!acceptable(blob.pub.publicArea)) {
        qWarning() << "Remote access: the TPM returned an unexpected device key; not using it";
        return Status::Failed;
    }
    return writeKeyFile(path, blob);
}

// Finds this user's newest usable key for authority on this machine (newest
// generation first). A file with bad properties or one this TPM cannot load
// (even with a freshly rebuilt primary) is skipped with a warning, never
// silently used. With create (a sign-in), this user's own proven-unusable
// files are pruned first -- never a file that still loads, never on a passing
// error, never another user's file -- and a new key is made under the next
// free generation, so generations cannot run out. On Ok, handle (if wanted)
// is loaded and must be flushed. Missing: no key (none created); Bad: only
// unusable keys and create is off; Unavailable: a lasting reason for no key;
// Failed: a passing TPM or file error.
Status openKey(const QString& authority, bool create, KeyBlob& blob, ESYS_TR* handle)
{
    if (keyDirectory().isEmpty()) return Status::Unavailable;
    // The TPM first: key names carry its tag.
    Tpm& t = tpm();
    switch (t.open()) {
    case Tpm::Open::Ok: break;
    case Tpm::Open::Absent: return Status::Unavailable;
    case Tpm::Open::Transient: return Status::Failed;
    }
    int highest = highestGeneration(authority);
    if (highest == 0 && !create) return Status::Missing;

    bool refreshed = false;
    bool sawBad = false;
    QVector<Unusable> unusable;
    for (int generation = highest; generation >= 1; --generation) {
        const QString path = keyPath(authority, generation);
        if (!exists(path)) continue;
        const QString name = DeviceKey::keyName(authority, generation);
        QString why;
        KeyBlob candidate;
        const FileCheck check = readKeyFile(path, candidate, why);
        if (check != FileCheck::Good) {
            qWarning().noquote() << "Remote access: device key" << name << "is not usable (" << why << "); not using it";
            sawBad = true;
            if (check == FileCheck::Malformed) unusable.append({generation, path, candidate.device, candidate.inode});
            continue;
        }
        ESYS_TR loaded = ESYS_TR_NONE;
        const Status status = loadKey(t, candidate, loaded, name, refreshed);
        if (status == Status::Failed) return Status::Failed;
        if (status == Status::Bad) {
            sawBad = true;
            unusable.append({generation, path, candidate.device, candidate.inode});
            continue;
        }
        if (handle != nullptr) *handle = loaded;
        else Esys_FlushContext(t.esys(), loaded);
        blob = candidate;
        return Status::Ok;
    }
    if (!create) return sawBad ? Status::Bad : Status::Missing;

    // Prune only files judged under this TPM's current name (a refresh could
    // in theory have changed the tag), and never reuse a pruned number.
    int highestPruned = 0;
    QList<int> pruned;
    for (const Unusable& judged : unusable) {
        if (keyPath(authority, judged.generation) != judged.path) continue;
        pruneKeyFile(judged);
        pruned.append(judged.generation);
        highestPruned = qMax(highestPruned, judged.generation);
    }
    // The lowest free number above everything still present and everything
    // pruned; else (blocked by untrusted files) the lowest free number above
    // the pruned ones; else any free number.
    int generation = qMax(highestGeneration(authority), highestPruned) + 1;
    for (int floor : {highestPruned, 0}) {
        if (generation <= MaxGeneration) break;
        for (int g = floor + 1; g <= MaxGeneration; ++g) {
            // Never a number pruned in this call: another instance may still
            // hold its old device and inode, which a new file could reuse.
            if (!pruned.contains(g) && !exists(keyPath(authority, g))) { generation = g; break; }
        }
    }
    if (generation > MaxGeneration) {
        qWarning() << "Remote access: no free device key name (other files block them); device key unavailable";
        return Status::Bad;
    }
    if (sawBad) qWarning() << "Remote access: creating a new device key under a new name";

    const QString path = keyPath(authority, generation);
    const QString name = DeviceKey::keyName(authority, generation);
    KeyBlob created;
    const Status status = createKey(t, path, created, refreshed);
    if (status == Status::Missing) {
        // Another instance created this generation first: use its key.
        KeyBlob winner;
        QString why;
        if (readKeyFile(path, winner, why) != FileCheck::Good) return Status::Failed;
        ESYS_TR loaded = ESYS_TR_NONE;
        if (loadKey(t, winner, loaded, name, refreshed) != Status::Ok) return Status::Failed;
        if (handle != nullptr) *handle = loaded;
        else Esys_FlushContext(t.esys(), loaded);
        blob = winner;
        return Status::Ok;
    }
    if (status != Status::Ok) return status;
    if (handle != nullptr && loadKey(t, created, *handle, name, refreshed) != Status::Ok) return Status::Failed;
    blob = created;
    qInfo() << "Remote access: device key created in the TPM";
    return Status::Ok;
}

}

// The public key of the authority's device key. status says why it is empty:
// Failed is a passing TPM problem, anything else is lasting (no TPM, no key).
static QString publicKeyOf(const QString& authority, Status& status)
{
    QMutexLocker lock(&mutex());
    KeyBlob blob;
    status = openKey(authority, true, blob, nullptr);
    if (status != Status::Ok) {
        if (status != Status::Unavailable) qWarning() << "Remote access: device key unavailable for now";
        return {};
    }
    return QString::fromLatin1(spkiOf(blob.pub.publicArea).toBase64());
}

QString DeviceKey::publicKey() const
{
    Status status = Status::Ok;
    return publicKeyOf(m_Authority, status);
}

PlankBrokerClient::DeviceSignature DeviceKey::sign(const QByteArray& message) const
{
    using Signature = PlankBrokerClient::DeviceSignature;
    if (message.isEmpty()) return {Signature::Failed, {}};
    QMutexLocker lock(&mutex());
    KeyBlob blob;
    ESYS_TR key = ESYS_TR_NONE;
    const Status status = openKey(m_Authority, false, blob, &key);
    // No key, only unusable keys, or a lasting reason for no TPM: no proof,
    // so a bound session is refused and ended rather than stuck; a re-sign-in
    // follows. A passing TPM problem is Failed and keeps the session.
    if (status == Status::Missing || status == Status::Bad || status == Status::Unavailable)
        return {Signature::NoKey, {}};
    if (status != Status::Ok) return {Signature::Failed, {}};

    Tpm& t = tpm();
    const QByteArray hash = QCryptographicHash::hash(message, QCryptographicHash::Sha256);
    TPM2B_DIGEST digest {};
    digest.size = UINT16(hash.size());
    std::memcpy(digest.buffer, hash.constData(), size_t(hash.size()));
    TPMT_SIG_SCHEME scheme {};
    scheme.scheme = TPM2_ALG_ECDSA;
    scheme.details.ecdsa.hashAlg = TPM2_ALG_SHA256;
    // A null ticket: allowed for an unrestricted signing key.
    TPMT_TK_HASHCHECK validation {};
    validation.tag = TPM2_ST_HASHCHECK;
    validation.hierarchy = TPM2_RH_NULL;
    TPMT_SIGNATURE* signature = nullptr;
    TSS2_RC rc = Esys_Sign(t.esys(), key, ESYS_TR_PASSWORD, ESYS_TR_NONE, ESYS_TR_NONE,
                           &digest, &scheme, &validation, &signature);
    QByteArray der;
    if (rc == TSS2_RC_SUCCESS && signature != nullptr && signature->sigAlg == TPM2_ALG_ECDSA &&
            signature->signature.ecdsa.hash == TPM2_ALG_SHA256) {
        TPMT_TK_VERIFIED* verified = nullptr;
        rc = Esys_VerifySignature(t.esys(), key, ESYS_TR_NONE, ESYS_TR_NONE, ESYS_TR_NONE,
                                  &digest, signature, &verified);
        Esys_Free(verified);
        if (rc == TSS2_RC_SUCCESS) {
            const TPMS_SIGNATURE_ECC& ecc = signature->signature.ecdsa;
            der = BrokerTpmKeyFile::derFromRs(
                QByteArray(reinterpret_cast<const char*>(ecc.signatureR.buffer), ecc.signatureR.size),
                QByteArray(reinterpret_cast<const char*>(ecc.signatureS.buffer), ecc.signatureS.size));
        }
    }
    Esys_Free(signature);
    if (t.esys() != nullptr) Esys_FlushContext(t.esys(), key);
    if (rc != TSS2_RC_SUCCESS) {
        t.afterError(rc);
        qWarning().noquote() << "Remote access: the TPM could not sign with the device key:" << rcText(rc);
    }
    return der.isEmpty() ? Signature{Signature::Failed, {}} :
                           Signature{Signature::Signed, QString::fromLatin1(der.toBase64())};
}

void applyDeviceHooks(PlankBrokerClient::Config& config, bool withSigner)
{
    const DeviceKey key(QStringLiteral("%1:%2").arg(config.host.trimmed().toLower()).arg(config.port));
    // Runs on the sign-in worker thread, so a short wait is fine. A passing TPM
    // problem (Failed) is tried once more after a moment: a brief hiccup must
    // not silently turn into an unbound session that is not remembered. If it
    // still fails, DeviceKeyTrouble tells the sign-in to carry on unbound and
    // to let the user know.
    const QString authority = QStringLiteral("%1:%2").arg(config.host.trimmed().toLower()).arg(config.port);
    config.devicePublicKey = [authority]() {
        Status status = Status::Ok;
        QString result = publicKeyOf(authority, status);
        if (status == Status::Failed) {
            QThread::msleep(200);
            result = publicKeyOf(authority, status);
            if (status == Status::Failed) {
                qWarning() << "Remote access: the TPM device key failed twice; this sign-in will not be remembered on this computer";
                throw PlankBrokerClient::DeviceKeyTrouble();
            }
        }
        return result;
    };
    if (withSigner) config.deviceSigner = [key](const QByteArray& message) { return key.sign(message); };
}

}
