#include "brokerdevicekey.h"

// Platforms without a device key (Linux built without tpm2-tss, other unix):
// no key, so the broker gets no device_key and the session is unbound, and a
// signer (never installed here) would report NoKey. See brokerdevicekey.h.

namespace BrokerDeviceKey {

QString DeviceKey::keyName(const QString&, int) { return {}; }

QString DeviceKey::publicKey() const
{
    Q_UNUSED(m_Authority)
    return {};
}

PlankBrokerClient::DeviceSignature DeviceKey::sign(const QByteArray&) const
{
    return {PlankBrokerClient::DeviceSignature::NoKey, {}};
}

void applyDeviceHooks(PlankBrokerClient::Config& config, bool withSigner)
{
    Q_UNUSED(config)
    Q_UNUSED(withSigner)
}

}
