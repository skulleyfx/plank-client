#pragma once

#include <QByteArray>
#include <QCryptographicHash>
#include <QFile>
#include <QString>

// Identifies this machine for the Linux Secret Service items, so two machines
// sharing one home folder (NFS, roaming profiles) keep a session each. (The
// TPM key files carry a tag of the TPM itself instead.) Never the raw machine id:
// a SHA-256 of it with an application prefix (as systemd recommends), first
// 16 hex digits.

namespace BrokerMachineId {

// Tag for a machine-id file's contents; empty when the id is unusable.
inline QString tagFor(const QByteArray& contents)
{
    const QByteArray id = contents.trimmed().toLower();
    if (id.size() != 32) return {};
    for (const char c : id) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return {};
    }
    if (id == QByteArray(32, '0')) return {};
    return QString::fromLatin1(QCryptographicHash::hash(QByteArrayLiteral("la.instinctual.PLANK.broker\n") + id,
                                                        QCryptographicHash::Sha256).toHex().left(16));
}

// /etc/machine-id, else /var/lib/dbus/machine-id; empty when neither is usable.
inline QString tag()
{
    for (const char* path : {"/etc/machine-id", "/var/lib/dbus/machine-id"}) {
        QFile file(QString::fromLatin1(path));
        if (!file.open(QIODevice::ReadOnly)) continue;
        const QString t = tagFor(file.read(256));
        if (!t.isEmpty()) return t;
    }
    return {};
}

}
