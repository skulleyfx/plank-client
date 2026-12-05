#pragma once

#include "plankbrokerclient.h"

#include <QString>
#include <utility>

// Per-user, non-exportable device key for device-bound broker sessions
// (section 14.2). Ported from the Fernweh client (Finn Jaeger, GPLv3):
// app/backend/brokerdevicekey.{h,cpp}.
//
// One ECDSA P-256 key per broker authority (host:port) and generation; a key
// that turns out unusable is replaced under a new generation. Only the public
// SPKI and request signatures (ASN.1 DER) leave this class.
//
// Implementations (exactly one is built):
// - brokerdevicekey_win.cpp: CNG, in the TPM (Microsoft Platform Crypto
//   Provider) when available, else the Microsoft Software Key Storage
//   Provider; persisted under the signed-in user (not machine scope), export
//   policy 0, signing usage.
// - brokerdevicekey_mac.mm: a permanent key in the user's login (file-based)
//   keychain, never with a keychain UI prompt.
// - brokerdevicekey_linux.cpp (Linux with tpm2-tss): a signing-only P-256
//   key created in the TPM (ESAPI via /dev/tpmrm0) under the owner
//   hierarchy's standard ECC storage primary (SRK template); only the
//   TPM-wrapped blob is stored, per user, in
//   <AppLocalData>/broker-keys/<keyName>.tpm (0600); the key name carries a
//   tag of this TPM's storage primary, so a shared home never mixes machines
//   (not even clones with one machine id). A lasting
//   reason (no TPM, the user is not in the tss group, an owner password on
//   the TPM): no key, as below; a passing TPM error is Failed. Proven
//   unusable key files of this user are pruned at the next sign-in. Never a
//   software key.
// - brokerdevicekey_other.cpp: no key. publicKey() is empty and sign() is
//   NoKey, so sign-in is unbound (an in-memory session).
namespace BrokerDeviceKey {

class DeviceKey
{
public:
    explicit DeviceKey(QString authority) : m_Authority(std::move(authority)) {}
    // Base64 SPKI; creates the key on first use. Empty when unavailable.
    QString publicKey() const;
    // Never creates a key: a missing (or unusable) key is NoKey.
    PlankBrokerClient::DeviceSignature sign(const QByteArray& message) const;
    // The platform's name for the key of this authority and generation (CNG
    // key name, keychain application tag, TPM key file name); empty where
    // there is no key.
    static QString keyName(const QString& authority, int generation = 1);

private:
    QString m_Authority;
};

// Fills the device hooks of config for host:port where the platform has a
// device key (Windows, macOS, Linux with a usable TPM); elsewhere config is
// left unbound.
// deviceSigner is installed only when withSigner is true (a bound session);
// the publicKey hook always where supported.
void applyDeviceHooks(PlankBrokerClient::Config& config, bool withSigner);

}
