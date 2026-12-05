#pragma once

#include "plankbroker.h"

#include <QByteArray>

// Pure helpers for the Linux TPM device key (brokerdevicekey_linux.cpp), kept
// free of tpm2-tss so the tests can cover them on any platform.
//
// Key file (<AppLocalData>/broker-keys/<keyName>.tpm, mode 0600):
//   "PLANKTPM" | version 0x01 | u16 BE n | n bytes marshalled TPM2B_PUBLIC
//                             | u16 BE m | m bytes marshalled TPM2B_PRIVATE
// The private part is wrapped by the TPM's storage primary key: it is useless
// without this TPM (and its owner seed), so the file holds no usable secret.

namespace BrokerTpmKeyFile {

inline QByteArray magic() { return QByteArrayLiteral("PLANKTPM"); }
constexpr char Version = 0x01;
constexpr int MaxFileSize = 4096;
constexpr int MaxPartSize = 2048;

inline QByteArray pack(const QByteArray& publicPart, const QByteArray& privatePart)
{
    if (publicPart.isEmpty() || privatePart.isEmpty() ||
            publicPart.size() > MaxPartSize || privatePart.size() > MaxPartSize) return {};
    QByteArray file = magic();
    file += Version;
    for (const QByteArray* part : {&publicPart, &privatePart}) {
        file += char((part->size() >> 8) & 0xff);
        file += char(part->size() & 0xff);
        file += *part;
    }
    return file;
}

// false on any framing error (wrong magic/version, bad lengths, trailing bytes).
inline bool unpack(const QByteArray& file, QByteArray& publicPart, QByteArray& privatePart)
{
    publicPart.clear();
    privatePart.clear();
    const int header = magic().size() + 1;
    if (file.size() > MaxFileSize || file.size() < header + 4 ||
            !file.startsWith(magic()) || file.at(magic().size()) != Version) return false;
    int offset = header;
    QByteArray parts[2];
    for (QByteArray& part : parts) {
        if (file.size() - offset < 2) return false;
        const int size = (int(static_cast<unsigned char>(file.at(offset))) << 8) |
                int(static_cast<unsigned char>(file.at(offset + 1)));
        offset += 2;
        if (size <= 0 || size > MaxPartSize || file.size() - offset < size) return false;
        part = file.mid(offset, size);
        offset += size;
    }
    if (offset != file.size()) return false;
    publicPart = parts[0];
    privatePart = parts[1];
    return true;
}

// A TPM ECC parameter (big-endian, leading zeros may be dropped) as exactly
// 32 bytes; empty when it does not fit P-256.
inline QByteArray fixed32(const QByteArray& value)
{
    QByteArray v = value;
    while (v.size() > 32 && v.front() == '\0') v.remove(0, 1);
    if (v.isEmpty() || v.size() > 32) return {};
    return QByteArray(32 - v.size(), '\0') + v;
}

// SPKI DER of the TPM's public point (x, y); empty when malformed.
inline QByteArray spkiFromPoint(const QByteArray& x, const QByteArray& y)
{
    const QByteArray fx = fixed32(x), fy = fixed32(y);
    if (fx.isEmpty() || fy.isEmpty()) return {};
    return PlankBroker::p256Spki(QByteArray(1, '\x04') + fx + fy);
}

// ASN.1 DER ECDSA signature from the TPM's (r, s); empty when malformed.
inline QByteArray derFromRs(const QByteArray& r, const QByteArray& s)
{
    const QByteArray fr = fixed32(r), fs = fixed32(s);
    if (fr.isEmpty() || fs.isEmpty()) return {};
    return PlankBroker::ecdsaDer(fr + fs);
}

}
