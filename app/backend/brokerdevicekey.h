#pragma once

#include "plankbrokerclient.h"

#include <QString>

// Per-user, non-exportable device key for device-bound broker sessions
// (section 14.2). Ported from the Fernweh client (Finn Jaeger, GPLv3):
// app/backend/brokerdevicekey.{h,cpp}.
//
// Windows: an ECDSA P-256 key in the CNG Microsoft Software Key Storage
// Provider, persisted under the signed-in user (not machine scope), export
// policy 0 (private part cannot be exported), signing-only usage, named
// per broker authority. Only the public SPKI and request signatures leave
// this class. Other platforms have no key: sign-in is unbound.
namespace BrokerDeviceKey {

class WindowsKey
{
public:
    explicit WindowsKey(QString authority) : m_Authority(std::move(authority)) {}
    // Base64 SPKI; creates the key on first use. Empty when unavailable.
    QString publicKey() const;
    // Never creates a key: a missing key is NoKey.
    PlankBrokerClient::DeviceSignature sign(const QByteArray& message) const;
    static QString keyName(const QString& authority);

private:
    QString m_Authority;
};

// Fills the device hooks of config for host:port (Windows only; elsewhere
// config is left unbound). deviceSigner is installed only when
// withSigner is true (a bound session), publicKey hook always on Windows.
void applyDeviceHooks(PlankBrokerClient::Config& config, bool withSigner);

}
